#include "ps2_runtime.h"
#include "ps2_log.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "game_overrides.h"
#include "ps2_interpreter.h"
#include "ps2_runtime_macros.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_guest_memory.h"
#define PS2_PINE_SERVER_IMPL
#include "runtime/ps2_pine_server.h"
#include "ThreadNaming.h"
#include "Kernel/Stubs/Audio.h"
#include "Kernel/Stubs/GS.h"
#include "Kernel/Stubs/MPEG.h"
#include "ps2_host_backend.h"
#include "ps2_iop_host.h"
#include "ps2x/iop/iop_audio.h"
#include "ps2x/iop/iop_subsystem.h"
#include "runtime/ps2_wasapi_audio.h"
#include "runtime/ps2_mtvu.h"
#include "runtime/basara_settings.h"
#include "runtime/ps2_pad.h"
#include "runtime/subtitle_overlay.h"
#include "runtime/text_overlay.h"
#include "runtime/combat_sandbox.h"
#include "runtime/discord_rpc_win.h"
#include "runtime/gs/basara_pcsx2_gs.h"
#include "runtime/gs/gs_shared_present.h"
#include "runtime/gs/gs_dump.h"
#include "runtime/bug_catcher.h"
#include "Kernel/Syscalls/Helpers/State.h"

#include <iostream>
#include <stdexcept>
#include <fstream>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

extern "C" void rlDrawRenderBatchActive(void);
#include <ctime>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <limits>
#include <chrono>
#include <atomic>
#include <thread>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <sstream>

#if !defined(PLATFORM_VITA) && !defined(__ANDROID__)
extern "C" void glfwSetWindowAttrib(void *window, int attrib, int value);
extern "C" void *glfwGetCurrentContext(void);
#endif

namespace ps2_stubs
{
    void resetSifState();
}

#define ELF_MAGIC 0x464C457F // "\x7FELF" in little endian
#define ET_EXEC 2            // Executable file
#define EM_MIPS 8            // MIPS architecture
#define PT_LOAD 1            // Loadable segment

static constexpr int FB_WIDTH = 640;
static constexpr int FB_HEIGHT = 512;
static constexpr int DEFAULT_DISPLAY_HEIGHT = 448;
static constexpr uint32_t DEFAULT_FB_SIZE = FB_WIDTH * FB_HEIGHT * 4;
static constexpr uint32_t DEFAULT_FB_ADDR = (PS2_RAM_SIZE - DEFAULT_FB_SIZE - 0x10000u);
#if defined(PLATFORM_VITA)
static constexpr int HOST_WINDOW_WIDTH = 960;
static constexpr int HOST_WINDOW_HEIGHT = 544;
#else
static constexpr int HOST_WINDOW_WIDTH = FB_WIDTH;
static constexpr int HOST_WINDOW_HEIGHT = DEFAULT_DISPLAY_HEIGHT;

static int initialBasaraAspectMode()
{
    return basara::settings::aspectMode();
}
#endif
struct ElfHeader
{
    uint32_t magic;
    uint8_t elf_class;
    uint8_t endianness;
    uint8_t version;
    uint8_t os_abi;
    uint8_t abi_version;
    uint8_t padding[7];
    uint16_t type;
    uint16_t machine;
    uint32_t version2;
    uint32_t entry;
    uint32_t phoff;
    uint32_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};

struct ProgramHeader
{
    uint32_t type;
    uint32_t offset;
    uint32_t vaddr;
    uint32_t paddr;
    uint32_t filesz;
    uint32_t memsz;
    uint32_t flags;
    uint32_t align;
};

struct SectionHeader
{
    uint32_t name;
    uint32_t type;
    uint32_t flags;
    uint32_t addr;
    uint32_t offset;
    uint32_t size;
    uint32_t link;
    uint32_t info;
    uint32_t addralign;
    uint32_t entsize;
};

namespace
{
    std::mutex g_smcMutex;
    std::vector<std::pair<uint32_t, uint32_t>> g_smcExecTextRanges;
    std::vector<uint32_t> g_smcOrigTextWords;
    std::vector<PS2Runtime::RecompiledFunction> g_smcOrigFunctionTable;
    std::unordered_set<PS2Runtime::RecompiledFunction> g_smcInvalidatedFunctions;
    std::atomic<uint32_t> g_smcLogCount{0u};

    // Plays the emulated SPU2 mix (ps2x::iop::readAudioFrames) through a dedicated event-driven
    // WASAPI thread (falling back to Raylib stream if WASAPI fails). PS2X_AUDIO=0 disables it.
    struct HostSpu2Output
    {
        static constexpr unsigned kFrames = 1024u;
        static constexpr size_t kMaxQueued = 19200u;
        static constexpr size_t kTrimTo = 4800u;
        ps2x::audio::WasapiOutput wasapi;
        bool useWasapi = false;
        AudioStream stream{};
        bool ready = false;
        std::vector<int16_t> buffer;

        static size_t pullFrames(int16_t *dst, size_t maxFrames, void *)
        {
            return ps2x::iop::readAudioFrames(dst, maxFrames);
        }

        static size_t queuedFrames(void *)
        {
            return ps2x::iop::queuedAudioFrames();
        }

        void start()
        {
            const char *env = std::getenv("PS2X_AUDIO");
            if (env && env[0] == '0')
                return;
            const char *forceRaylib = std::getenv("BASARA_RAYLIB_AUDIO");
            if (!forceRaylib || forceRaylib[0] == '\0' || forceRaylib[0] == '0')
            {
                useWasapi = wasapi.start(&pullFrames, &queuedFrames, nullptr);
                if (useWasapi)
                    return;
            }
            if (!IsAudioDeviceReady())
                return;
            SetAudioStreamBufferSizeDefault(static_cast<int>(kFrames));
            stream = LoadAudioStream(48000u, 16u, 2u);
            ready = IsAudioStreamValid(stream);
            if (!ready)
                return;
            buffer.assign(static_cast<size_t>(kFrames) * 2u, 0);
            PlayAudioStream(stream);
        }

        void pump()
        {
            if (useWasapi || !ready)
                return;
            const size_t queued = ps2x::iop::queuedAudioFrames();
            if (queued > kMaxQueued)
            {
                std::vector<int16_t> discard((queued - kTrimTo) * 2u);
                (void)ps2x::iop::readAudioFrames(discard.data(), queued - kTrimTo);
            }
            while (IsAudioStreamProcessed(stream))
            {
                const size_t got = ps2x::iop::readAudioFrames(buffer.data(), kFrames);
                std::fill(buffer.begin() + static_cast<std::ptrdiff_t>(got * 2u), buffer.end(), int16_t{0});
                UpdateAudioStream(stream, buffer.data(), static_cast<int>(kFrames));
            }
        }

        void stop()
        {
            if (useWasapi)
            {
                wasapi.stop();
                useWasapi = false;
            }
            if (!ready)
                return;
            StopAudioStream(stream);
            UnloadAudioStream(stream);
            ready = false;
        }
    };

    constexpr uint32_t kGuestHeapDefaultBase = 0x00100000u;
    constexpr uint32_t kGuestHeapDefaultAlignment = 16u;
    constexpr uint32_t kGuestHeapSafetyPad = 0x1000u;
    constexpr uint32_t kGuestHeapHardLimit = 0x01F00000u;

    constexpr uint32_t COP0_CAUSE_EXCCODE_MASK = 0x0000007Cu;
    constexpr uint32_t COP0_CAUSE_BD = 0x80000000u;
    constexpr uint32_t COP0_STATUS_EXL = 0x00000002u;
    constexpr uint32_t COP0_STATUS_BEV = 0x00400000u;
    constexpr uint32_t EXCEPTION_VECTOR_GENERAL = 0x80000080u;
    constexpr uint32_t EXCEPTION_VECTOR_TLB_REFILL = 0x80000000u;
    constexpr uint32_t EXCEPTION_VECTOR_BOOT = 0xBFC00200u;

    struct DispatchHistory
    {
        std::array<uint32_t, 64> pcs{};
        uint32_t next = 0u;
        bool wrapped = false;
    };

    thread_local DispatchHistory g_dispatchHistory;

    bool computeFileCrc32(const std::string &path, uint32_t &crcOut)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            return false;
        }

        static const std::array<uint32_t, 256> table = []
        {
            std::array<uint32_t, 256> values{};
            for (uint32_t i = 0; i < values.size(); ++i)
            {
                uint32_t value = i;
                for (uint32_t bit = 0; bit < 8; ++bit)
                {
                    value = (value & 1u) ? (0xEDB88320u ^ (value >> 1u)) : (value >> 1u);
                }
                values[i] = value;
            }
            return values;
        }();

        uint32_t crc = 0xFFFFFFFFu;
        std::array<uint8_t, 16 * 1024> buffer{};
        while (file.good())
        {
            file.read(reinterpret_cast<char *>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            const std::streamsize count = file.gcount();
            for (std::streamsize i = 0; i < count; ++i)
            {
                crc = table[(crc ^ buffer[static_cast<size_t>(i)]) & 0xFFu] ^ (crc >> 8u);
            }
        }
        if (file.bad())
        {
            return false;
        }
        crcOut = ~crc;
        return true;
    }

    bool computeFilePcsx2XorCrc(const std::string &path, uint32_t &crcOut)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            return false;
        }
        uint32_t crc = 0u;
        uint32_t word = 0u;
        while (file.read(reinterpret_cast<char *>(&word), sizeof(word)))
        {
            crc ^= word;
        }
        if (file.gcount() > 0)
        {
            uint32_t tail = 0u;
            std::memcpy(&tail, &word, static_cast<size_t>(file.gcount()));
            crc ^= tail;
        }
        if (file.bad())
        {
            return false;
        }
        crcOut = crc;
        return true;
    }

    void pushDispatchPc(uint32_t pc)
    {
        DispatchHistory &h = g_dispatchHistory;
        h.pcs[h.next] = pc;
        h.next = (h.next + 1u) % static_cast<uint32_t>(h.pcs.size());
        if (h.next == 0u)
        {
            h.wrapped = true;
        }
    }

    std::string formatDispatchHistory()
    {
        const DispatchHistory &h = g_dispatchHistory;
        const uint32_t count = h.wrapped ? static_cast<uint32_t>(h.pcs.size()) : h.next;
        if (count == 0u)
        {
            return "(empty)";
        }

        std::ostringstream oss;
        bool first = true;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint32_t idx = (h.next + h.pcs.size() - count + i) % static_cast<uint32_t>(h.pcs.size());
            if (!first)
            {
                oss << " -> ";
            }
            first = false;
            oss << "0x" << std::hex << h.pcs[idx];
        }
        return oss.str();
    }

    uint32_t selectExceptionVector(const R5900Context *ctx, bool tlbRefill)
    {
        if (ctx->cop0_status & COP0_STATUS_BEV)
        {
            return EXCEPTION_VECTOR_BOOT;
        }
        return tlbRefill ? EXCEPTION_VECTOR_TLB_REFILL : EXCEPTION_VECTOR_GENERAL;
    }

    void seedVu0IdleSuccess(R5900Context *ctx)
    {
        if (!ctx)
        {
            return;
        }

        ctx->vu0_clip_flags = 0;
        ctx->vu0_clip_flags2 = 0;
        ctx->vu0_mac_flags = 0;
        ctx->vu0_status = 0;
        ctx->vu0_q = 1.0f;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));
        ctx->vu0_vpu_stat = 0;
        ctx->vu0_vpu_stat2 = 0;
    }

    void copyVu0ContextToState(const R5900Context *ctx, VU1State &state)
    {
        std::memset(&state, 0, sizeof(state));

        for (uint32_t i = 0; i < 32u; ++i)
        {
            _mm_storeu_ps(state.vf[i], ctx->vu0_vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            state.vi[i] = static_cast<int16_t>(ctx->vi[i]);
        }

        _mm_storeu_ps(state.acc, ctx->vu0_acc);
        state.q = ctx->vu0_q;
        state.p = ctx->vu0_p;
        state.i = ctx->vu0_i;
        alignas(16) uint32_t rWords[4]{};
        _mm_storeu_si128(reinterpret_cast<__m128i *>(rWords), _mm_castps_si128(ctx->vu0_r));
        state.r = 0x3F800000u | (rWords[0] & 0x007FFFFFu);
        state.pc = ctx->vu0_pc;
        state.mac = ctx->vu0_mac_flags;
        state.clip = ctx->vu0_clip_flags;
        state.status = ctx->vu0_status;
        state.itop = ctx->vu0_itop;
        state.dBitEnabled = (ctx->vu0_fbrst & (1u << 2)) != 0u;
        state.tBitEnabled = (ctx->vu0_fbrst & (1u << 3)) != 0u;

        state.vf[0][0] = 0.0f;
        state.vf[0][1] = 0.0f;
        state.vf[0][2] = 0.0f;
        state.vf[0][3] = 1.0f;
        state.vi[0] = 0;
    }

    void copyVu0StateToContext(const VU1State &state, R5900Context *ctx)
    {
        for (uint32_t i = 0; i < 32u; ++i)
        {
            ctx->vu0_vf[i] = _mm_loadu_ps(state.vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            ctx->vi[i] = static_cast<uint16_t>(state.vi[i]);
        }

        ctx->vu0_acc = _mm_loadu_ps(state.acc);
        ctx->vu0_q = state.q;
        ctx->vu0_p = state.p;
        ctx->vu0_i = state.i;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(state.r)));
        ctx->vu0_mac_flags = state.mac;
        ctx->vu0_clip_flags = state.clip;
        ctx->vu0_clip_flags2 = state.clip;
        ctx->vu0_status = static_cast<uint16_t>(state.status);
        ctx->vu0_itop = state.itop;
        ctx->vu0_pc = state.pc;
        ctx->vu0_tpc = state.pc;
        ctx->vu0_vpu_stat = (ctx->vu0_vpu_stat & 0xFF00u) | (state.stoppedByD ? (1u << 1) : 0u) | (state.stoppedByT ? (1u << 2) : 0u);
        ctx->vu0_vpu_stat2 = 0;

        ctx->vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
        ctx->vi[0] = 0;
    }

    void raiseCop0Exception(R5900Context *ctx, uint32_t exceptionCode, bool tlbRefill = false)
    {
        if (ctx->in_delay_slot)
        {
            ctx->cop0_epc = ctx->branch_pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~COP0_CAUSE_EXCCODE_MASK) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK) |
                              COP0_CAUSE_BD;
        }
        else
        {
            ctx->cop0_epc = ctx->pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~(COP0_CAUSE_EXCCODE_MASK | COP0_CAUSE_BD)) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK);
        }

        ctx->cop0_status |= COP0_STATUS_EXL;
        ctx->pc = selectExceptionVector(ctx, tlbRefill);
        ctx->in_delay_slot = false;
        ps2x::bug_catcher::reportAutoAnomaly(
            ps2x::bug_catcher::TriggerKind::Cop0Exception,
            (static_cast<uint64_t>(exceptionCode) << 32) ^ ctx->cop0_epc,
            "COP0 exception code=" + std::to_string(exceptionCode) + " epc=0x" +
                ([&]() {
                    std::ostringstream s;
                    s << std::hex << ctx->cop0_epc;
                    return s.str();
                })());
    }

    std::filesystem::path normalizeAbsolutePath(const std::filesystem::path &path)
    {
        if (path.empty())
        {
            return {};
        }

#if defined(PLATFORM_VITA)
        const std::string generic = path.generic_string();
        const std::size_t colon = generic.find(':');
        if (colon != std::string::npos && colon != 0u)
        {
            const std::size_t slash = generic.find_first_of("/\\");
            if (slash == std::string::npos || colon < slash)
            {
                return path.lexically_normal();
            }
        }
#endif

        std::error_code ec;
        const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
        if (ec)
        {
            return path.lexically_normal();
        }
        return absolute.lexically_normal();
    }

    PS2Runtime::IoPaths &runtimeIoPaths()
    {
        static PS2Runtime::IoPaths paths = []()
        {
            PS2Runtime::IoPaths defaults;
            std::error_code ec;
            const std::filesystem::path cwd = std::filesystem::current_path(ec);
            defaults.elfDirectory = ec ? std::filesystem::path(".") : cwd.lexically_normal();
            defaults.hostRoot = defaults.elfDirectory;
            defaults.cdRoot = defaults.elfDirectory;
            defaults.mcRoot = basara::recomp_launcher::hasDataDir()
                                  ? basara::recomp_launcher::dataPath("mc0")
                                  : (defaults.elfDirectory / "mc0");
            return defaults;
        }();

        return paths;
    }

    std::string readGuestPrintableString(const uint8_t *rdram, uint32_t addr, size_t maxLen)
    {
        std::string out;
        if (!rdram || maxLen == 0)
        {
            return out;
        }

        out.reserve(std::min<size_t>(maxLen, 64));
        for (size_t i = 0; i < maxLen; ++i)
        {
            const char ch = static_cast<char>(rdram[(addr + static_cast<uint32_t>(i)) & PS2_RAM_MASK]);
            if (ch == '\0')
            {
                break;
            }
            if (ch >= 0x20 && ch < 0x7F)
            {
                out.push_back(ch);
            }
            else
            {
                out.push_back('.');
            }
        }
        return out;
    }
}

static uint64_t UploadFrame(Texture2D &tex, Texture2D &outDrawTex, PS2Runtime *rt, uint32_t &outWidth, uint32_t &outHeight)
{
    static uint64_t s_lastPresentationTick = std::numeric_limits<uint64_t>::max();
    static uint64_t s_lastPublishedSeq = 0u;
    static bool s_hasLatchedInitialFrame = false;
    static uint32_t s_lastDisplayFbp = std::numeric_limits<uint32_t>::max();
    static uint32_t s_lastSourceFbp = std::numeric_limits<uint32_t>::max();
    static bool s_lastPreferred = false;
    static uint32_t s_lastWidth = 0u;
    static uint32_t s_lastHeight = 0u;
    static bool s_hasUploadedFrame = false;
    static bool s_lastFrameAvailable = false;
    static uint64_t s_lastValidTick = 0u;
    static std::vector<uint8_t> s_scratch;
    static std::vector<uint8_t> s_uploadBuffer(DEFAULT_FB_SIZE, 0u);
    auto uploadRgbaToTexture = [](Texture2D &dstTex, Texture2D &drawAlias, const void *rgbaPixels, uint32_t w, uint32_t h)
    {
        if (!rgbaPixels || w == 0u || h == 0u)
            return;
        if (static_cast<uint32_t>(dstTex.width) != w || static_cast<uint32_t>(dstTex.height) != h)
        {
            UnloadTexture(dstTex);
            Image img{};
            img.data = const_cast<void *>(rgbaPixels);
            img.width = static_cast<int>(w);
            img.height = static_cast<int>(h);
            img.mipmaps = 1;
            img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
            dstTex = LoadTextureFromImage(img);
            SetTextureFilter(dstTex, TEXTURE_FILTER_BILINEAR);
            drawAlias = dstTex;
        }
        else
        {
            UpdateTexture(dstTex, rgbaPixels);
        }
    };
    outDrawTex = tex;

    const uint64_t currentTick = std::max(
        rt->eeScheduler().currentVSyncTick(),
        rt->memory().gs().vsyncTick.load(std::memory_order_acquire));
    const uint64_t publishedSeq = ps2x::gs_present::currentPublishedSeq();
    const bool needsLatch = !s_hasLatchedInitialFrame ||
                            ((publishedSeq != 0u) ? (publishedSeq != s_lastPublishedSeq)
                                                  : (currentTick != s_lastPresentationTick));
    static const bool s_presentDiag = []()
    {
        const char *env = std::getenv("BASARA_PERF");
        return env != nullptr && env[0] != '\0' && env[0] != '0';
    }();
    // gow-native-pc (zzz-307): host-owned presentation acquisition metrics (fresh vs repeated vs unavailable + max hold age)
    struct PresentMetricsWindow
    {
        uint64_t polls = 0, fresh = 0, repeated = 0, unavailable = 0, skipped = 0, maxHoldNs = 0;
        uint64_t lastSeq = 0, sinceNewNs = 0, windowStartNs = 0;
        bool active = false;
    };
    static PresentMetricsWindow s_presMetrics{};
    auto recordPresentSample = [&](uint64_t seq, bool available)
    {
        if (!s_presentDiag)
            return;
        const uint64_t nowNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
        if (s_presMetrics.windowStartNs == 0u)
            s_presMetrics.windowStartNs = nowNs;
        ++s_presMetrics.polls;
        if (!available || seq == 0u)
        {
            ++s_presMetrics.unavailable;
            s_presMetrics.active = false;
        }
        else
        {
            if (s_presMetrics.active && nowNs >= s_presMetrics.sinceNewNs)
                s_presMetrics.maxHoldNs = std::max(s_presMetrics.maxHoldNs, nowNs - s_presMetrics.sinceNewNs);
            if (!s_presMetrics.active || seq != s_presMetrics.lastSeq)
            {
                if (s_presMetrics.active && seq > s_presMetrics.lastSeq)
                    s_presMetrics.skipped += seq - s_presMetrics.lastSeq - 1u;
                ++s_presMetrics.fresh;
                s_presMetrics.lastSeq = seq;
                s_presMetrics.sinceNewNs = nowNs;
                s_presMetrics.active = true;
            }
            else
            {
                ++s_presMetrics.repeated;
            }
        }
        if (nowNs - s_presMetrics.windowStartNs >= 5000000000ull)
        {
            const double sec = static_cast<double>(nowNs - s_presMetrics.windowStartNs) / 1e9;
            std::fprintf(stderr,
                         "[basara-present] window=%.3fs polls=%llu fresh=%llu repeated=%llu unavailable=%llu skipped=%llu acquire_hz=%.2f max_hold_ms=%.2f\n",
                         sec,
                         static_cast<unsigned long long>(s_presMetrics.polls),
                         static_cast<unsigned long long>(s_presMetrics.fresh),
                         static_cast<unsigned long long>(s_presMetrics.repeated),
                         static_cast<unsigned long long>(s_presMetrics.unavailable),
                         static_cast<unsigned long long>(s_presMetrics.skipped),
                         sec > 0.0 ? (static_cast<double>(s_presMetrics.fresh) / sec) : 0.0,
                         static_cast<double>(s_presMetrics.maxHoldNs) / 1e6);
            s_presMetrics.polls = s_presMetrics.fresh = s_presMetrics.repeated = 0u;
            s_presMetrics.unavailable = s_presMetrics.skipped = s_presMetrics.maxHoldNs = 0u;
            s_presMetrics.windowStartNs = nowNs;
        }
    };

    if (GSSharedPresent::Active())
    {
        GSSharedPresent::Frame sf{};
        if (!GSSharedPresent::Acquire(sf))
        {
            recordPresentSample(0u, false);
            outWidth = (s_lastWidth != 0u) ? s_lastWidth : FB_WIDTH;
            outHeight = (s_lastHeight != 0u) ? s_lastHeight : DEFAULT_DISPLAY_HEIGHT;
            return 0u;
        }
        const bool hasImage = !sf.blank && sf.texture != 0u && sf.width > 0u && sf.height > 0u;
        recordPresentSample(sf.sequence, !sf.blank && sf.texture != 0u);
        if (!hasImage)
        {
            static bool s_clearedBlack = false;
            if (!s_clearedBlack)
            {
                Image blankImg = GenImageColor(FB_WIDTH, FB_HEIGHT, BLACK);
                uploadRgbaToTexture(tex, outDrawTex, blankImg.data, FB_WIDTH, FB_HEIGHT);
                UnloadImage(blankImg);
                s_clearedBlack = true;
            }
            outDrawTex = tex;
            outWidth = FB_WIDTH;
            outHeight = DEFAULT_DISPLAY_HEIGHT;
            s_lastValidTick = sf.vsyncTick;
            s_hasUploadedFrame = true;
            return sf.vsyncTick;
        }
        outDrawTex.id = sf.texture;
        outDrawTex.width = static_cast<int>(sf.width);
        outDrawTex.height = static_cast<int>(sf.height);
        outDrawTex.mipmaps = 1;
        outDrawTex.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
        outWidth = sf.width;
        outHeight = sf.height;
        s_lastWidth = sf.width;
        s_lastHeight = sf.height;
        s_lastValidTick = sf.vsyncTick;
        s_hasUploadedFrame = true;
        return sf.vsyncTick;
    }

    const uint64_t metricSeq = (publishedSeq != 0u) ? publishedSeq : currentTick;
    if (needsLatch)
    {
        // Note: latchHostPresentationFrame() runs on the game thread at VBlankEnd
        // so that the OpenGL hardware GS backend stays strictly single-threaded.
        s_lastPresentationTick = currentTick;
        s_lastPublishedSeq = publishedSeq;
        s_hasLatchedInitialFrame = true;
    }
    else if (s_hasUploadedFrame)
    {
        recordPresentSample(metricSeq, s_lastFrameAvailable);
        outWidth = (s_lastWidth != 0u) ? s_lastWidth : FB_WIDTH;
        outHeight = (s_lastHeight != 0u) ? s_lastHeight : DEFAULT_DISPLAY_HEIGHT;
        return s_lastValidTick;
    }

    s_scratch.clear();
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t displayFbp = 0u;
    uint32_t sourceFbp = 0u;
    bool usedPreferredDisplaySource = false;
    if (!rt->gs().copyLatchedHostPresentationFrame(s_scratch,
                                                   width,
                                                   height,
                                                   &displayFbp,
                                                   &sourceFbp,
                                                   &usedPreferredDisplaySource))
    {
        recordPresentSample(metricSeq, false);
        Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, MAGENTA);
        uploadRgbaToTexture(tex, outDrawTex, blank.data, FB_WIDTH, FB_HEIGHT);
        UnloadImage(blank);
        outWidth = FB_WIDTH;
        outHeight = DEFAULT_DISPLAY_HEIGHT;
        s_lastWidth = outWidth;
        s_lastHeight = outHeight;
        s_lastValidTick = 0u;
        s_lastFrameAvailable = false;
        s_hasUploadedFrame = true;
        return 0u;
    }
    recordPresentSample(metricSeq, true);
    s_lastFrameAvailable = true;

    PS2_IF_AGRESSIVE_LOGS({
        static uint32_t s_uploadDebugCount = 0u;
        if (s_uploadDebugCount < 128u ||
            displayFbp != s_lastDisplayFbp ||
            sourceFbp != s_lastSourceFbp ||
            usedPreferredDisplaySource != s_lastPreferred ||
            width != s_lastWidth ||
            height != s_lastHeight)
        {
            std::cout << "[frame:upload] idx=" << s_uploadDebugCount
                      << " tick=" << currentTick
                      << " displayFbp=" << displayFbp
                      << " sourceFbp=" << sourceFbp
                      << " size=" << width << "x" << height
                      << " preferred=" << static_cast<uint32_t>(usedPreferredDisplaySource ? 1u : 0u)
                      << std::endl;
        }
        ++s_uploadDebugCount;
    });
    s_lastDisplayFbp = displayFbp;
    s_lastSourceFbp = sourceFbp;
    s_lastPreferred = usedPreferredDisplaySource;
    s_lastWidth = width;
    s_lastHeight = height;

    if (!s_scratch.empty() && width != 0u && height != 0u)
    {
        uploadRgbaToTexture(tex, outDrawTex, s_scratch.data(), width, height);
    }
    static uint32_t s_savedFrameSnaps = 0u;
    static const char *s_snapPrefix = std::getenv("BASARA_SNAP_PREFIX");
    static uint32_t s_snapEvery = []() -> uint32_t {
        if (const char *env = std::getenv("BASARA_SNAP_EVERY"); env && *env)
        {
            return static_cast<uint32_t>(std::strtoul(env, nullptr, 10));
        }
        return 0u;
    }();
    static uint64_t s_snapAfter = []() -> uint64_t {
        if (const char *env = std::getenv("BASARA_SNAP_AFTER"); env && *env)
        {
            return static_cast<uint64_t>(std::strtoull(env, nullptr, 10));
        }
        return 0u;
    }();
    if (s_snapEvery > 0u && !s_scratch.empty() && width != 0u && height != 0u &&
        currentTick > 0u && currentTick >= s_snapAfter && (currentTick % s_snapEvery) == 0u &&
        s_savedFrameSnaps < 64u)
    {
        Image img{};
        img.data = s_scratch.data();
        img.width = static_cast<int>(width);
        img.height = static_cast<int>(height);
        img.mipmaps = 1;
        img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
        const std::string prefix = (s_snapPrefix && *s_snapPrefix) ? std::string(s_snapPrefix) : ([]() {
            const auto dir = basara::recomp_launcher::dataLogDir();
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            return (dir / "gs_vsync_").string();
        })();
        const std::string outPath = prefix + std::to_string(currentTick) + ".png";
        ExportImage(img, outPath.c_str());
        std::cout << "[screenshot] Exported GS frame to " << outPath << " (" << width << "x" << height << ")" << std::endl;
        ++s_savedFrameSnaps;
    }
    outWidth = width;
    outHeight = height;
    s_lastValidTick = currentTick;
    s_hasUploadedFrame = true;
    return currentTick;
}

PS2Runtime::PS2Runtime()
{
    m_iopHost = std::make_unique<PS2IopHostAdapter>(*this);
    m_iopSubsystem = std::make_unique<ps2x::iop::IopSubsystem>(*m_iopHost);

    m_eeScheduler = std::make_unique<EeScheduler>(*this);
    m_memory.setEeCycleSync([](void *scheduler, bool limitsChanged)
                            { static_cast<EeScheduler *>(scheduler)->syncDeferredCycles(limitsChanged); },
                            m_eeScheduler.get());

    // Assign rather than memset: R5900Context's constructor zeroes itself and
    // then applies the COP0 reset values, which a memset here would discard.
    m_cpuContext = R5900Context{};

    // R0 is always zero in MIPS
    m_cpuContext.r[0] = _mm_set1_epi32(0);
    m_cpuContext.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
    m_cpuContext.vu0_q = 1.0f;
    m_cpuContext.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));

    // Stack pointer (SP) and global pointer (GP) will be set by the loaded ELF

    m_loadedModules.clear();
    m_guestHeapBlocks.clear();
    // Patch 0032: runtime's own allocator & invocation stacks live below 0x00100000 (kernel area).
    m_guestHeapBase = kRuntimeAllocatorBase;
    m_guestHeapEnd = kRuntimeAllocatorBase;
    m_guestHeapLimit = kRuntimeAllocatorEnd;
    m_guestHeapSuggestedBase = kRuntimeAllocatorBase;
    m_guestHeapConfigured = false;
    m_asyncCallbackStackFloor = kInvocationStackFloor;
    m_asyncCallbackStackTop = kInvocationStackBase;
    ps2x::bug_catcher::registerActiveRuntime(this);
}

void PS2Runtime::setDebugUiCallbacks(DebugUiCallback initCallback,
                                     DebugUiCallback drawCallback,
                                     DebugUiCallback shutdownCallback,
                                     void *userData)
{
    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }

    m_debugUiInitCallback = initCallback;
    m_debugUiDrawCallback = drawCallback;
    m_debugUiShutdownCallback = shutdownCallback;
    m_debugUiUserData = userData;
}

PS2Runtime::~PS2Runtime()
{
    ps2x::bug_catcher::registerActiveRuntime(nullptr);
    try
    {
        requestStop();
        void ps2SilenceAllHostPadActuators();
        ps2SilenceAllHostPadActuators();
        if (m_iopHost)
        {
            m_iopHost->stopWorker();
        }
        m_iopSubsystem.reset();
        m_iopHost.reset();
#if defined(PLATFORM_VITA)
        m_audioBackend.stopAll();
        m_audioBackend.setAudioReady(false);
#else
        if (IsAudioDeviceReady())
        {
            CloseAudioDevice();
            m_audioBackend.setAudioReady(false);
        }
#endif
        if (m_debugUiInitialized && m_debugUiShutdownCallback)
        {
            m_debugUiShutdownCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = false;
        }

        if (IsWindowReady())
        {
            CloseWindow();
        }

        m_loadedModules.clear();
    }
    catch (const std::exception &e)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: unknown" << std::endl;
    }
}

namespace
{
    thread_local bool g_inIopCycles = false;
    inline void flushIopDebtBeforeEeIopAccess(EeScheduler *scheduler, PS2IopHostAdapter *iopHost)
    {
        if (g_inIopCycles || g_ps2OnIopThread)
        {
            return;
        }
        if (scheduler)
        {
            scheduler->flushIopDebt();
        }
        if (iopHost && iopHost->isWorkerEnabled())
        {
            iopHost->waitWorkerIdle();
            iopHost->drainDeferred();
        }
    }
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModule(std::string_view path, const void *arguments, uint32_t argumentSize)
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModule(path, arguments, argumentSize);
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModuleBuffer(guestAddress, arguments, argumentSize);
}

bool PS2Runtime::stopIopModule(int32_t moduleId, int32_t *result)
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->stopModule(moduleId, result);
}

ps2x::iop::RpcAbi PS2Runtime::selectIopRpcAbi(const ps2x::iop::RpcAbiRequest &request) const
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    return m_iopSubsystem->selectRpcAbi(request);
}

bool PS2Runtime::canBindIopRpc(uint32_t sid) const noexcept
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    return m_iopSubsystem->canBindRpc(sid);
}

ps2x::iop::RpcResult PS2Runtime::handleIopRpc(uint8_t *rdram, R5900Context *ctx, ps2x::iop::RpcRequest request)
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    auto scope = m_iopHost->enterCall(ctx, rdram);
    request.callToken = scope.token();
    return m_iopSubsystem->handleRpc(request);
}

void PS2Runtime::notifyIopSifTransfer(uint8_t *rdram, const ps2x::iop::SifTransfer &transfer)
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    auto scope = m_iopHost->enterCall(nullptr, rdram);
    m_iopSubsystem->onSifTransfer(transfer);
}

void PS2Runtime::advanceIopEeCycles(uint64_t eeCycles) noexcept
{
    if (m_iopHost)
    {
        m_iopHost->enqueueOrRunSlice(eeCycles, [this](uint64_t c)
                                     {
                                         g_inIopCycles = true;
                                         m_iopSubsystem->runEeCycles(c);
                                         g_inIopCycles = false;
                                     });
        return;
    }
    if (eeCycles == 0u)
        return;
    g_inIopCycles = true;
    m_iopSubsystem->runEeCycles(eeCycles);
    g_inIopCycles = false;
}

void PS2Runtime::resetIop()
{
    if (m_iopHost)
    {
        m_iopHost->waitWorkerIdle();
        m_iopHost->drainDeferred();
    }
    m_iopSubsystem->reset();
}

ps2x::iop::DebugSnapshot PS2Runtime::iopDebugSnapshot() const
{
    if (m_iopHost && m_iopHost->isWorkerEnabled())
    {
        m_iopHost->waitWorkerIdle();
        m_iopHost->drainDeferred();
    }
    return m_iopSubsystem->debugSnapshot();
}

uint32_t PS2Runtime::allocateIopMemory(uint32_t size, uint32_t alignment)
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    return m_iopSubsystem ? m_iopSubsystem->allocateMemory(size, alignment) : 0u;
}

bool PS2Runtime::freeIopMemory(uint32_t address)
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    return m_iopSubsystem && m_iopSubsystem->freeMemory(address);
}

bool PS2Runtime::readIopMemory(uint32_t address, void *destination, size_t size) const
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    return m_iopSubsystem && m_iopSubsystem->readMemory(address, destination, size);
}

bool PS2Runtime::writeIopMemory(uint32_t address, const void *source, size_t size)
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    return m_iopSubsystem && m_iopSubsystem->writeMemory(address, source, size);
}

bool PS2Runtime::zeroIopMemory(uint32_t address, size_t size)
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    return m_iopSubsystem && m_iopSubsystem->zeroMemory(address, size);
}

bool PS2Runtime::isIopMemoryRange(uint32_t address, size_t size) const
{
    flushIopDebtBeforeEeIopAccess(m_eeScheduler.get(), m_iopHost.get());
    return m_iopSubsystem && m_iopSubsystem->isMemoryRange(address, size);
}

bool PS2Runtime::syncCoreSubsystems()
{
    uint8_t *const rdram = m_memory.getRDRAM();
    uint8_t *const gsVram = m_memory.getGSVRAM();
    if (!rdram || !gsVram)
    {
        return false;
    }

    if (m_boundRdram == rdram && m_boundGSVram == gsVram)
    {
        return true;
    }

    m_gs.init(gsVram, static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &m_memory.gs());
    m_gifArbiter.setProcessPacketFn([this](const uint8_t *data, uint32_t size)
                                    { m_gs.processGIFPacket(data, size); });
    m_memory.setGifArbiter(&m_gifArbiter);
    m_memory.setVu1MscalCallback([this](uint32_t startPC, uint32_t top, uint32_t itop)
                                 {
                                     uint32_t workerFbrst = 0u;
                                     if (ps2x::mtvu::workerContext(&m_memory, workerFbrst))
                                     {
                                         m_vu1.state().dBitEnabled = (workerFbrst & (1u << 10)) != 0u;
                                         m_vu1.state().tBitEnabled = (workerFbrst & (1u << 11)) != 0u;
                                         m_vu1.execute(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                       m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                       m_gs, &m_memory, startPC, top, itop, 65536);
                                         const uint32_t statBits =
                                             (m_vu1.state().stoppedByD ? 0x0200u : 0u) |
                                             (m_vu1.state().stoppedByT ? 0x0400u : 0u);
                                         ps2x::mtvu::publishWorkerVpuStat(&m_memory, statBits);
                                         return;
                                     }
                                     R5900Context *cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
                                     if (!cpuContext)
                                     {
                                         cpuContext = &m_cpuContext;
                                     }
                                     m_vu1.state().dBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
                                     m_vu1.state().tBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
                                     m_vu1.execute(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                   m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                   m_gs, &m_memory, startPC, top, itop, 65536);
                                     cpuContext->vu0_vpu_stat =
                                         (cpuContext->vu0_vpu_stat & ~0x0600u) |
                                         (m_vu1.state().stoppedByD ? 0x0200u : 0u) |
                                         (m_vu1.state().stoppedByT ? 0x0400u : 0u); });
    m_memory.setVu1MscntCallback([this](uint32_t top, uint32_t itop)
                                 {
                                     uint32_t workerFbrst = 0u;
                                     if (ps2x::mtvu::workerContext(&m_memory, workerFbrst))
                                     {
                                         m_vu1.state().dBitEnabled = (workerFbrst & (1u << 10)) != 0u;
                                         m_vu1.state().tBitEnabled = (workerFbrst & (1u << 11)) != 0u;
                                         m_vu1.resume(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                      m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                      m_gs, &m_memory, top, itop, 65536);
                                         const uint32_t statBits =
                                             (m_vu1.state().stoppedByD ? 0x0200u : 0u) |
                                             (m_vu1.state().stoppedByT ? 0x0400u : 0u);
                                         ps2x::mtvu::publishWorkerVpuStat(&m_memory, statBits);
                                         return;
                                     }
                                     R5900Context *cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
                                     if (!cpuContext)
                                     {
                                         cpuContext = &m_cpuContext;
                                     }
                                     m_vu1.state().dBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
                                     m_vu1.state().tBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
                                     m_vu1.resume(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                  m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                  m_gs, &m_memory, top, itop, 65536);
                                     cpuContext->vu0_vpu_stat =
                                         (cpuContext->vu0_vpu_stat & ~0x0600u) |
                                         (m_vu1.state().stoppedByD ? 0x0200u : 0u) |
                                         (m_vu1.state().stoppedByT ? 0x0400u : 0u); });
    resetIop();
    m_vu0.reset();
    m_vu1.reset();
    ps2x::mtvu::attach(
        &m_memory,
        &m_gs,
        &m_vu1,
        &m_gifArbiter,
        [this]() -> uint32_t
        {
            R5900Context *ctx = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
            return ctx ? ctx->vu0_fbrst : m_cpuContext.vu0_fbrst;
        },
        [this](uint32_t bits)
        {
            R5900Context *ctx = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
            if (!ctx)
                ctx = &m_cpuContext;
            ctx->vu0_vpu_stat = (ctx->vu0_vpu_stat & ~0x0600u) | (bits & 0x0600u);
        });

    m_boundRdram = rdram;
    m_boundGSVram = gsVram;
    return true;
}

bool PS2Runtime::initialize(const char *title)
{
    try
    {
        if (!m_memory.initialize())
        {
            std::cerr << "Failed to initialize PS2 memory" << std::endl;
            return false;
        }

#if defined(PLATFORM_VITA)
        if (!syncCoreSubsystems())
        {
            std::cerr << "Failed to bind runtime core subsystems" << std::endl;
            return false;
        }
        InitWindow(HOST_WINDOW_WIDTH, HOST_WINDOW_HEIGHT, title); // raylib vita does not support audio
        SetTargetFPS(0);
#else
        basara::settings::init();
        {
            bool enableBlackBox = basara::settings::autoBugCapture();
            if (const char *envBb = std::getenv("BASARA_BLACKBOX"); envBb && *envBb)
            {
                enableBlackBox = (envBb[0] != '0');
            }
            else
            {
                const char *mAfter = std::getenv("BASARA_TEST_BUG_MANUAL_AFTER");
                const char *aAfter = std::getenv("BASARA_TEST_BUG_AUTO_AFTER");
                if ((mAfter && *mAfter && std::strtoull(mAfter, nullptr, 10) > 0u) ||
                    (aAfter && *aAfter && std::strtoull(aAfter, nullptr, 10) > 0u))
                {
                    enableBlackBox = true;
                }
            }
            ps2x::bug_catcher::blackBoxSetEnabled(enableBlackBox);
        }
        const unsigned int cfgFlags = FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_ALWAYS_RUN |
                                      (basara::settings::vsync() ? FLAG_VSYNC_HINT : 0u);
        SetConfigFlags(cfgFlags);
        const int aspectInit = initialBasaraAspectMode();
        const int initW = (aspectInit == 3) ? 1045 : ((aspectInit == 1) ? 796 : HOST_WINDOW_WIDTH);
        InitWindow(initW, HOST_WINDOW_HEIGHT, title);
        SetExitKey(KEY_NULL); // ESC is mapped to Circle/Back in controls.ini & F1 keybind cancel; use window close / Alt+F4 to quit.
        extern void ps2ApplyWin32WindowBranding(void *nativeHandle);
        ps2ApplyWin32WindowBranding(GetWindowHandle());
        extern void ps2LoadHostControllerDb();
        ps2LoadHostControllerDb();
        InitAudioDevice();
        m_audioBackend.setAudioReady(IsAudioDeviceReady());
        ps2x::audio::setMasterAudioVolume(basara::settings::masterVolume());
        ps2x::spu2::setCoreGain(0, basara::settings::bgmVolume());
        ps2x::spu2::setCoreGain(1, basara::settings::sfxVolume());
        if (basara::settings::fullscreen())
        {
            basara::settings::requestFullscreenToggle();
        }
        SetTargetFPS(0);

        {
            const bool wantSharedPresent = []()
            {
#if defined(__ANDROID__)
                return false;
#else
                if (ps2x::gs_dump::getReplayConfig().enabled)
                    return false;
                if (basara::settings::pcsx2GsMode() != 0)
                    return false;
                if (const char *sw = std::getenv("PS2X_GS_SW"); sw && sw[0] == '1')
                    return false;
                if (const char *th = std::getenv("BASARA_GS_THREAD"); th && th[0] == '0')
                    return false;
                if (const char *dp = std::getenv("PS2X_GS_DIRECT_PRESENT"); dp && dp[0] == '0')
                    return false;
                if (const char *se = std::getenv("BASARA_SNAP_EVERY"); se && *se && std::strtoul(se, nullptr, 10) > 0u)
                    return false;
                return true;
#endif
            }();
            struct SharedHostContextGuard
            {
                bool active = false;
                explicit SharedHostContextGuard(bool enable) : active(enable)
                {
                    if (active)
                        GSSharedPresent::CaptureHostContext();
                }
                ~SharedHostContextGuard()
                {
                    if (active)
                        GSSharedPresent::RestoreHostContext();
                }
            } sharedCtxGuard(wantSharedPresent);

            if (!syncCoreSubsystems())
            {
                std::cerr << "Failed to bind runtime core subsystems" << std::endl;
                return false;
            }
        }
#endif
        if (m_debugUiInitCallback)
        {
            m_debugUiInitCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = true;
        }

        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Failed to initialize PS2 runtime: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "Failed to initialize PS2 runtime: unknown exception" << std::endl;
    }

    return false;
}

bool PS2Runtime::loadELF(const std::string &elfPath)
{
    configureIoPathsFromElf(elfPath);

    std::ifstream file(elfPath, std::ios::binary);
    if (!file)
    {
        std::cerr << "Failed to open ELF file: " << elfPath << std::endl;
        return false;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff fileSize = file.tellg();
    if (fileSize < static_cast<std::streamoff>(sizeof(ElfHeader)))
    {
        std::cerr << "ELF file is too small: " << elfPath << std::endl;
        return false;
    }
    file.seekg(0, std::ios::beg);

    ElfHeader header{};
    if (!file.read(reinterpret_cast<char *>(&header), sizeof(header)))
    {
        std::cerr << "Failed to read ELF header from: " << elfPath << std::endl;
        return false;
    }

    if (header.magic != ELF_MAGIC)
    {
        std::cerr << "Invalid ELF magic number" << std::endl;
        return false;
    }

    if (header.elf_class != 1u || header.endianness != 1u)
    {
        std::cerr << "Unsupported ELF format (expected 32-bit little-endian)." << std::endl;
        return false;
    }

    if (header.machine != EM_MIPS || header.type != ET_EXEC)
    {
        std::cerr << "Not a MIPS executable ELF file" << std::endl;
        return false;
    }

    if (header.phnum != 0u && header.phentsize < sizeof(ProgramHeader))
    {
        std::cerr << "Unsupported ELF program-header entry size: " << header.phentsize << std::endl;
        return false;
    }

    const uint64_t programHeaderTableEnd =
        static_cast<uint64_t>(header.phoff) +
        static_cast<uint64_t>(header.phnum) * static_cast<uint64_t>(header.phentsize);
    if (programHeaderTableEnd > static_cast<uint64_t>(fileSize))
    {
        std::cerr << "ELF program-header table is out of range." << std::endl;
        return false;
    }

    m_cpuContext.pc = header.entry;
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);

    uint32_t maxLoadedRdramEnd = kGuestHeapDefaultBase;
    uint32_t moduleBase = std::numeric_limits<uint32_t>::max();
    uint32_t moduleEnd = 0u;
    bool loadedAnySegment = false;

    for (uint16_t i = 0; i < header.phnum; i++)
    {
        const uint64_t phOffset =
            static_cast<uint64_t>(header.phoff) +
            static_cast<uint64_t>(i) * static_cast<uint64_t>(header.phentsize);
        if (phOffset + sizeof(ProgramHeader) > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF program header " << i << " is out of range." << std::endl;
            return false;
        }

        ProgramHeader ph{};
        file.seekg(static_cast<std::streamoff>(phOffset), std::ios::beg);
        if (!file.read(reinterpret_cast<char *>(&ph), sizeof(ph)))
        {
            std::cerr << "Failed to read ELF program header " << i << std::endl;
            return false;
        }

        if (ph.type != PT_LOAD || ph.memsz == 0u)
        {
            continue;
        }

        if (ph.filesz > ph.memsz)
        {
            std::cerr << "ELF segment " << i << " has filesz > memsz." << std::endl;
            return false;
        }

        const uint64_t segmentFileEnd = static_cast<uint64_t>(ph.offset) + static_cast<uint64_t>(ph.filesz);
        if (segmentFileEnd > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF segment " << i << " exceeds file bounds." << std::endl;
            return false;
        }

        const bool scratch =
            ph.vaddr >= PS2_SCRATCHPAD_BASE &&
            ph.vaddr < (PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE);

        uint32_t physAddr = 0u;
        try
        {
            physAddr = m_memory.translateAddress(ph.vaddr);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Failed to translate ELF segment " << i
                      << " virtual address 0x" << std::hex << ph.vaddr
                      << std::dec << ": " << e.what() << std::endl;
            return false;
        }
        const uint64_t regionSize = scratch ? static_cast<uint64_t>(PS2_SCRATCHPAD_SIZE)
                                            : static_cast<uint64_t>(PS2_RAM_SIZE);
        const uint64_t segmentMemEnd = static_cast<uint64_t>(physAddr) + static_cast<uint64_t>(ph.memsz);
        if (segmentMemEnd > regionSize)
        {
            std::cerr << "ELF segment " << i << " exceeds "
                      << (scratch ? "scratchpad" : "RDRAM")
                      << " bounds (vaddr=0x" << std::hex << ph.vaddr
                      << " memsz=0x" << ph.memsz << std::dec << ")." << std::endl;
            return false;
        }

        uint8_t *destBase = scratch ? m_memory.getScratchpad() : m_memory.getRDRAM();
        if (!destBase)
        {
            std::cerr << "ELF segment " << i << " has no destination memory backing." << std::endl;
            return false;
        }

        uint8_t *dest = destBase + physAddr;
        if (ph.filesz > 0u)
        {
            file.seekg(static_cast<std::streamoff>(ph.offset), std::ios::beg);
            if (!file.read(reinterpret_cast<char *>(dest), ph.filesz))
            {
                std::cerr << "Failed to read ELF segment " << i << " payload." << std::endl;
                return false;
            }
        }

        if (ph.memsz > ph.filesz)
        {
            std::memset(dest + ph.filesz, 0, ph.memsz - ph.filesz);
        }

        RUNTIME_LOG("Loading segment: 0x" << std::hex << ph.vaddr
                                          << " - 0x" << (static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz))
                                          << " (filesz: 0x" << ph.filesz
                                          << ", memsz: 0x" << ph.memsz << ")"
                                          << std::dec << std::endl);

        if (!scratch)
        {
            maxLoadedRdramEnd = std::max(maxLoadedRdramEnd, static_cast<uint32_t>(segmentMemEnd));
        }

        if (ph.flags & 0x1u) // PF_X
        {
            const uint64_t execEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.filesz);
            if (execEnd <= std::numeric_limits<uint32_t>::max())
            {
                m_memory.registerCodeRegion(ph.vaddr, static_cast<uint32_t>(execEnd));
            }
        }

        loadedAnySegment = true;
        moduleBase = std::min(moduleBase, ph.vaddr);
        const uint64_t segmentVirtualEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz);
        const uint32_t clampedVirtualEnd =
            (segmentVirtualEnd > std::numeric_limits<uint32_t>::max())
                ? std::numeric_limits<uint32_t>::max()
                : static_cast<uint32_t>(segmentVirtualEnd);
        moduleEnd = std::max(moduleEnd, clampedVirtualEnd);
    }

    if (!loadedAnySegment)
    {
        std::cerr << "ELF contains no loadable PT_LOAD segments." << std::endl;
        return false;
    }

    if (maxLoadedRdramEnd > PS2_RAM_SIZE)
    {
        maxLoadedRdramEnd = PS2_RAM_SIZE;
    }

    {
        std::vector<std::pair<uint32_t, uint32_t>> execRanges;
        const uint64_t shTableEnd =
            static_cast<uint64_t>(header.shoff) +
            static_cast<uint64_t>(header.shnum) * static_cast<uint64_t>(header.shentsize);
        if (header.shoff != 0u &&
            header.shnum != 0u &&
            header.shentsize >= sizeof(SectionHeader) &&
            shTableEnd <= static_cast<uint64_t>(fileSize))
        {
            for (uint16_t i = 0; i < header.shnum; ++i)
            {
                const uint64_t shOffset =
                    static_cast<uint64_t>(header.shoff) +
                    static_cast<uint64_t>(i) * static_cast<uint64_t>(header.shentsize);
                SectionHeader sh{};
                file.seekg(static_cast<std::streamoff>(shOffset), std::ios::beg);
                if (!file.read(reinterpret_cast<char *>(&sh), sizeof(sh)))
                {
                    break;
                }
                // SHF_ALLOC | SHF_EXECINSTR without SHF_WRITE (excludes mutable .data sections).
                if (sh.size == 0u || (sh.flags & 0x7u) != 0x6u)
                {
                    continue;
                }
                const uint64_t shEnd64 = static_cast<uint64_t>(sh.addr) + static_cast<uint64_t>(sh.size);
                const uint64_t clampedStart64 = std::max<uint64_t>(sh.addr, g_ps2RecompiledFunctionTableBase);
                const uint64_t clampedEnd64 = std::min<uint64_t>(shEnd64, g_ps2RecompiledFunctionTableEnd);
                if (clampedEnd64 <= clampedStart64)
                {
                    continue;
                }
                const uint32_t alignedStart = static_cast<uint32_t>((clampedStart64 + 3u) & ~uint64_t{3u});
                const uint32_t alignedEnd = static_cast<uint32_t>(clampedEnd64 & ~uint64_t{3u});
                if (alignedEnd > alignedStart)
                {
                    execRanges.emplace_back(alignedStart, alignedEnd);
                }
            }
        }
        if (execRanges.empty() && g_ps2RecompiledFunctionTableEnd > g_ps2RecompiledFunctionTableBase)
        {
            execRanges.emplace_back(g_ps2RecompiledFunctionTableBase, g_ps2RecompiledFunctionTableEnd);
        }

        std::lock_guard<std::mutex> lock(g_smcMutex);
        g_smcExecTextRanges = std::move(execRanges);
        g_smcOrigFunctionTable.clear();
        g_smcInvalidatedFunctions.clear();
        const uint8_t *rdramBase = m_memory.getRDRAM();
        if (g_ps2RecompiledFunctionTableSlotCount > 0u && rdramBase != nullptr)
        {
            g_smcOrigTextWords.resize(g_ps2RecompiledFunctionTableSlotCount);
            for (uint32_t slot = 0u; slot < g_ps2RecompiledFunctionTableSlotCount; ++slot)
            {
                const uint32_t addr = g_ps2RecompiledFunctionTableBase + (slot << 2);
                const uint32_t phys = addr & PS2_RAM_MASK;
                uint32_t word = 0u;
                if (phys + sizeof(uint32_t) <= PS2_RAM_SIZE)
                {
                    std::memcpy(&word, rdramBase + phys, sizeof(word));
                }
                g_smcOrigTextWords[slot] = word;
            }
        }
        else
        {
            g_smcOrigTextWords.clear();
        }
    }

    // Patch 0032: keep the runtime's own guest memory below 0x00100000 (ps2_guest_memory.h).
    {
        std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
        m_asyncCallbackStackFloor = kInvocationStackFloor;
        m_asyncCallbackStackTop = kInvocationStackBase;
    }
    RUNTIME_LOG("[ps2xRuntime] game image ends at 0x" << std::hex << maxLoadedRdramEnd
                                                      << "; runtime guest memory in 0x"
                                                      << kRuntimeGuestMemoryBase << "-0x"
                                                      << kRuntimeGuestMemoryEnd << std::dec << std::endl);

    LoadedModule module;
    module.name = elfPath.substr(elfPath.find_last_of("/\\") + 1);
    module.baseAddress = (moduleBase == std::numeric_limits<uint32_t>::max()) ? 0x00100000u : moduleBase;
    module.size = (moduleEnd > module.baseAddress) ? static_cast<size_t>(moduleEnd - module.baseAddress) : 0u;
    module.active = true;

    m_loadedModules.push_back(module);

    uint32_t elfCrc32 = 0u;
    const bool elfCrc32Valid = computeFileCrc32(elfPath, elfCrc32);
    if (!elfCrc32Valid)
    {
        std::cerr << "[ps2xIOP] failed to compute ELF CRC32 for '" << elfPath << "'" << std::endl;
    }
    ps2x::iop::GameIdentity identity;
    identity.elfName = module.name;
    identity.entryPoint = m_cpuContext.pc;
    identity.crc32 = elfCrc32;
    std::string romError;
    if (!m_romDevice.configure(identity, &romError))
    {
        std::cerr << "[ROM0] failed to configure profile: " << romError << std::endl;
        return false;
    }

    m_iopSubsystem->reset();

    ps2_game_overrides::applyMatching(*this,
                                      elfPath,
                                      m_cpuContext.pc,
                                      elfCrc32,
                                      elfCrc32Valid);

    {
        uint32_t pineCrc = 0u;
        const bool pineCrcValid = computeFilePcsx2XorCrc(elfPath, pineCrc);
        char crcBuf[16]{};
        std::snprintf(crcBuf, sizeof(crcBuf), "%08x", pineCrcValid ? pineCrc : (elfCrc32Valid ? elfCrc32 : 0u));
        std::string serial = module.name;
        if (module.name == "SLPM_668.48" || module.name == "slpm_668.48")
        {
            serial = "SLPM-66848";
        }
        std::string title = (serial == "SLPM-66848") ? "Sengoku Basara 2: Heroes" : module.name;
        std::string gameVer = (serial == "SLPM-66848") ? "1.02" : "1.00";
        const std::filesystem::path cnfPath = runtimeIoPaths().cdRoot / "SYSTEM.CNF";
        std::ifstream cnfFile(cnfPath);
        if (cnfFile.is_open())
        {
            std::string line;
            while (std::getline(cnfFile, line))
            {
                const size_t eqPos = line.find('=');
                if (eqPos == std::string::npos)
                    continue;
                std::string k = line.substr(0, eqPos);
                std::string v = line.substr(eqPos + 1);
                auto trimStr = [](std::string &s)
                {
                    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
                        s.erase(s.begin());
                    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
                        s.pop_back();
                };
                trimStr(k);
                trimStr(v);
                if (k == "VER" && !v.empty())
                {
                    gameVer = v;
                }
            }
        }
        ps2x::pine::setGameIdentity(title, serial, crcBuf, gameVer);
    }

    RUNTIME_LOG("ELF file loaded successfully. Entry point: 0x" << std::hex << m_cpuContext.pc << std::dec);
    return true;
}

const PS2Runtime::IoPaths &PS2Runtime::getIoPaths()
{
    return runtimeIoPaths();
}

void PS2Runtime::setIoPaths(const IoPaths &paths)
{
    IoPaths normalized = paths;
    normalized.elfPath = normalizeAbsolutePath(normalized.elfPath);
    normalized.elfDirectory = normalizeAbsolutePath(normalized.elfDirectory);
    normalized.hostRoot = normalizeAbsolutePath(normalized.hostRoot);
    normalized.cdRoot = normalizeAbsolutePath(normalized.cdRoot);
    normalized.mcRoot = normalizeAbsolutePath(normalized.mcRoot);
    normalized.cdImage = normalizeAbsolutePath(normalized.cdImage);

    if (normalized.elfDirectory.empty() && !normalized.elfPath.empty())
    {
        normalized.elfDirectory = normalized.elfPath.parent_path();
    }

    if (normalized.hostRoot.empty())
    {
        normalized.hostRoot = normalized.elfDirectory;
    }
    if (normalized.cdRoot.empty())
    {
        normalized.cdRoot = normalized.elfDirectory;
    }
    if (normalized.mcRoot.empty())
    {
        normalized.mcRoot = basara::recomp_launcher::hasDataDir()
                                ? basara::recomp_launcher::dataPath("mc0")
                                : (normalized.elfDirectory / "mc0");
    }

    runtimeIoPaths() = normalized;
}

void PS2Runtime::configureIoPathsFromElf(const std::string &elfPath)
{
    IoPaths paths = runtimeIoPaths();
    paths.elfPath = normalizeAbsolutePath(std::filesystem::path(elfPath));
    if (!paths.elfPath.empty())
    {
        paths.elfDirectory = paths.elfPath.parent_path();
    }

    if (!paths.elfDirectory.empty())
    {
        paths.hostRoot = paths.elfDirectory;
        paths.cdRoot = paths.elfDirectory;
        paths.mcRoot = basara::recomp_launcher::hasDataDir()
                           ? basara::recomp_launcher::dataPath("mc0")
                           : (paths.elfDirectory / "mc0");
    }

    setIoPaths(paths);
}

namespace
{
    bool generatedFunctionTableSlot(uint32_t address, uint32_t &slot)
    {
        if ((address & 3u) != 0u || g_ps2RecompiledFunctionTableSlotCount == 0u)
        {
            return false;
        }

        if (address < g_ps2RecompiledFunctionTableBase || address >= g_ps2RecompiledFunctionTableEnd)
        {
            return false;
        }

        const uint32_t offset = address - g_ps2RecompiledFunctionTableBase;
        slot = offset >> 2;
        return slot < g_ps2RecompiledFunctionTableSlotCount;
    }

    uint32_t guessMipsEntryFromTable(uint32_t pc)
    {
        if (g_ps2RecompiledFunctionTableSlotCount == 0u ||
            g_ps2RecompiledFunctionTableEnd <= g_ps2RecompiledFunctionTableBase)
        {
            return 0xFFFFFFFFu;
        }
        const uint32_t alignedPc = pc & ~3u;
        if (alignedPc < g_ps2RecompiledFunctionTableBase || alignedPc >= g_ps2RecompiledFunctionTableEnd)
        {
            return 0xFFFFFFFFu;
        }
        uint32_t slot = (alignedPc - g_ps2RecompiledFunctionTableBase) >> 2u;
        if (slot >= g_ps2RecompiledFunctionTableSlotCount)
        {
            slot = g_ps2RecompiledFunctionTableSlotCount - 1u;
        }

        constexpr uint32_t kMaxBackSlots = 32768u; // 128 KiB
        const uint32_t minSlot = (slot > kMaxBackSlots) ? (slot - kMaxBackSlots) : 0u;
        PS2Runtime::RecompiledFunction matchedFn = nullptr;
        uint32_t entrySlot = 0u;
        for (uint32_t s = slot;; --s)
        {
            PS2Runtime::RecompiledFunction fn = g_ps2RecompiledFunctionTable[s];
            if (fn != nullptr)
            {
                if (!matchedFn)
                {
                    matchedFn = fn;
                    entrySlot = s;
                }
                else if (fn == matchedFn)
                {
                    entrySlot = s;
                }
                else
                {
                    break;
                }
            }
            if (s == minSlot)
                break;
        }
        return matchedFn ? (g_ps2RecompiledFunctionTableBase + (entrySlot << 2u)) : 0xFFFFFFFFu;
    }
}

static std::vector<uint8_t> &nativeFunctionSlots()
{
    static std::vector<uint8_t> slots;
    if (slots.size() < g_ps2RecompiledFunctionTableSlotCount)
    {
        slots.resize(g_ps2RecompiledFunctionTableSlotCount, 0u);
    }
    return slots;
}

bool PS2Runtime::replaceFunction(uint32_t address, RecompiledFunction func)
{
    uint32_t slot = 0u;
    if (!generatedFunctionTableSlot(address, slot))
    {
        std::cerr << "[function-table] cannot replace guest PC 0x" << std::hex << address
                  << ": outside generated dense table [0x" << g_ps2RecompiledFunctionTableBase
                  << ", 0x" << g_ps2RecompiledFunctionTableEnd << ")"
                  << std::dec << std::endl;
        return false;
    }

    g_ps2RecompiledFunctionTable[slot] = func;
    std::vector<uint8_t> &slots = nativeFunctionSlots();
    if (slot < slots.size())
    {
        slots[slot] = 1u;
    }
    return true;
}

bool ps2IsNativeFunction(uint32_t address) noexcept
{
    uint32_t slot = 0u;
    if (!generatedFunctionTableSlot(address, slot))
    {
        return false;
    }
    const std::vector<uint8_t> &slots = nativeFunctionSlots();
    return slot < slots.size() && slots[slot] != 0u;
}

bool PS2Runtime::registerFunction(uint32_t address, RecompiledFunction func)
{
    if (!replaceFunction(address, func))
    {
        return false;
    }
    uint32_t slot = 0u;
    if (generatedFunctionTableSlot(address, slot) && slot < nativeFunctionSlots().size())
    {
        nativeFunctionSlots()[slot] = 0u;
    }
    return true;
}

bool PS2Runtime::hasFunction(uint32_t address) const
{
    uint32_t slot = 0u;
    return generatedFunctionTableSlot(address, slot) && g_ps2RecompiledFunctionTable[slot] != nullptr;
}

void ps2SyncSelfModifiedCode(PS2Runtime *runtime, uint8_t *rdram)
{
    std::lock_guard<std::mutex> lock(g_smcMutex);
    if (!runtime ||
        !rdram ||
        g_ps2RecompiledFunctionTableSlotCount == 0u ||
        g_smcOrigTextWords.size() != g_ps2RecompiledFunctionTableSlotCount)
    {
        return;
    }

    if (g_smcOrigFunctionTable.empty())
    {
        g_smcOrigFunctionTable.assign(
            g_ps2RecompiledFunctionTable,
            g_ps2RecompiledFunctionTable + g_ps2RecompiledFunctionTableSlotCount);
    }

    std::unordered_set<PS2Runtime::RecompiledFunction> newlyDirty;
    uint32_t samplePc = 0u;
    uint32_t sampleOrig = 0u;
    uint32_t sampleLive = 0u;

    for (const auto &range : g_smcExecTextRanges)
    {
        const uint32_t rangeStart = range.first;
        const uint32_t rangeEnd = range.second;
        if (rangeEnd <= rangeStart ||
            rangeStart < g_ps2RecompiledFunctionTableBase ||
            rangeEnd > g_ps2RecompiledFunctionTableEnd)
        {
            continue;
        }
        const uint32_t slotBegin = (rangeStart - g_ps2RecompiledFunctionTableBase) >> 2;
        const uint32_t slotEnd = (rangeEnd - g_ps2RecompiledFunctionTableBase) >> 2;
        const uint32_t boundedEnd = std::min<uint32_t>(slotEnd, g_ps2RecompiledFunctionTableSlotCount);
        for (uint32_t slot = slotBegin; slot < boundedEnd; ++slot)
        {
            const uint32_t addr = g_ps2RecompiledFunctionTableBase + (slot << 2);
            const uint32_t phys = addr & PS2_RAM_MASK;
            if (phys + sizeof(uint32_t) > PS2_RAM_SIZE)
            {
                continue;
            }
            uint32_t liveWord = 0u;
            std::memcpy(&liveWord, rdram + phys, sizeof(liveWord));
            const uint32_t origWord = g_smcOrigTextWords[slot];
            if (liveWord == origWord)
            {
                continue;
            }

            // Skip pure `jal 0x0` / `j 0x0` patches already handled natively by dispatchGuestBranch.
            const uint32_t liveOp = (liveWord >> 26) & 0x3Fu;
            if ((origWord == 0x0C000000u || origWord == 0x08000000u) &&
                (liveOp == 0x03u || liveOp == 0x02u))
            {
                continue;
            }

            uint32_t ownerSlot = slot;
            while (ownerSlot > 0u && g_smcOrigFunctionTable[ownerSlot] == nullptr)
            {
                --ownerSlot;
            }
            PS2Runtime::RecompiledFunction ownerFn = g_smcOrigFunctionTable[ownerSlot];
            if (ownerFn != nullptr && g_smcInvalidatedFunctions.insert(ownerFn).second)
            {
                newlyDirty.insert(ownerFn);
                if (samplePc == 0u)
                {
                    samplePc = addr;
                    sampleOrig = origWord;
                    sampleLive = liveWord;
                }
            }
        }
    }

    if (!newlyDirty.empty())
    {
        uint32_t clearedSlots = 0u;
        for (uint32_t i = 0u; i < g_ps2RecompiledFunctionTableSlotCount; ++i)
        {
            const PS2Runtime::RecompiledFunction origFn = g_smcOrigFunctionTable[i];
            if (origFn != nullptr && newlyDirty.count(origFn) != 0u)
            {
                g_ps2RecompiledFunctionTable[i] = nullptr;
                ++clearedSlots;
            }
        }

        static const bool s_perfLog = []()
        {
            const char *env = std::getenv("BASARA_PERF");
            return env != nullptr && env[0] != '\0' && env[0] != '0';
        }();
        if (s_perfLog && g_smcLogCount.fetch_add(1u, std::memory_order_relaxed) < 32u)
        {
            std::cerr << "[smc] invalidated " << newlyDirty.size()
                      << " AOT function(s) (cleared " << clearedSlots
                      << " slots), sample pc=0x" << std::hex << samplePc
                      << " orig=0x" << sampleOrig
                      << " live=0x" << sampleLive << std::dec << std::endl;
        }
    }
}

const char *describeGuestBranchKind(PS2Runtime::GuestBranchKind kind)
{
    switch (kind)
    {
    case PS2Runtime::GuestBranchKind::DirectJump:
        return "DirectJump";
    case PS2Runtime::GuestBranchKind::DirectCall:
        return "DirectCall";
    case PS2Runtime::GuestBranchKind::IndirectJump:
        return "IndirectJump";
    case PS2Runtime::GuestBranchKind::IndirectCall:
        return "IndirectCall";
    case PS2Runtime::GuestBranchKind::Return:
        return "Return";
    default:
        return "Unknown";
    }
}

bool g_ps2DispatchHistoryEnabled = []
{
    auto envOn = [](const char *name) -> bool
    {
        const char *value = std::getenv(name);
        return value != nullptr && value[0] != '\0' && value[0] != '0';
    };
    return envOn("DON_DISPATCH_HISTORY") ||
           envOn("BASARA_STACK_GUARD") ||
           envOn("BASARA_PERF") ||
           envOn("BASARA_TRACE");
}();

namespace
{
    bool isBasaraStackGuardActive() noexcept
    {
        static const bool s_enabled = []()
        {
            const char *env = std::getenv("BASARA_STACK_GUARD");
            return env != nullptr && env[0] != '\0' && env[0] != '0';
        }();
        return s_enabled;
    }

    std::atomic<bool> g_zeroPageGuardArmed{false};
    std::atomic<uint32_t> g_stackGuardReportCount{0u};
    std::mutex g_stackGuardLogMutex;

    struct BasaraPeekWatch
    {
        std::string raw;
        std::vector<int32_t> chainOffsets;
        uint32_t baseAddr = 0u;
        uint32_t lastVal = 0xDEADBEEFu;
        bool initialized = false;
    };

    std::vector<BasaraPeekWatch> parseBasaraPeekEnv()
    {
        std::vector<BasaraPeekWatch> out;
        const char *env = std::getenv("BASARA_PEEK");
        if (!env || !*env)
        {
            env = std::getenv("PS2X_PEEK");
        }
        if (!env || !*env)
        {
            return out;
        }
        std::string spec(env);
        size_t pos = 0;
        while (pos < spec.size())
        {
            const size_t comma = spec.find(',', pos);
            std::string item = spec.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            pos = (comma == std::string::npos) ? spec.size() : (comma + 1u);
            while (!item.empty() && (item.front() == ' ' || item.front() == '\t'))
                item.erase(item.begin());
            while (!item.empty() && (item.back() == ' ' || item.back() == '\t'))
                item.pop_back();
            if (item.empty())
                continue;

            BasaraPeekWatch w;
            w.raw = item;
            size_t i = 0;
            int depth = 0;
            while (i < item.size() && item[i] == '[')
            {
                ++depth;
                ++i;
            }
            char *endPtr = nullptr;
            w.baseAddr = static_cast<uint32_t>(std::strtoul(item.c_str() + i, &endPtr, 0));
            if (!endPtr || endPtr == item.c_str() + i)
                continue;
            i = static_cast<size_t>(endPtr - item.c_str());

            if (depth == 0)
            {
                // Simple guest u32 read at baseAddr (+ optional offset)
                int32_t off = 0;
                if (i < item.size() && (item[i] == '+' || item[i] == '-'))
                {
                    off = static_cast<int32_t>(std::strtol(item.c_str() + i, &endPtr, 0));
                }
                w.baseAddr = static_cast<uint32_t>(static_cast<int32_t>(w.baseAddr) + off);
            }
            else
            {
                for (int d = 0; d < depth; ++d)
                {
                    int32_t off = 0;
                    if (i < item.size() && (item[i] == '+' || item[i] == '-'))
                    {
                        off = static_cast<int32_t>(std::strtol(item.c_str() + i, &endPtr, 0));
                        i = static_cast<size_t>(endPtr - item.c_str());
                    }
                    w.chainOffsets.push_back(off);
                    if (i < item.size() && item[i] == ']')
                        ++i;
                }
                int32_t tailOff = 0;
                if (i < item.size() && (item[i] == '+' || item[i] == '-'))
                {
                    tailOff = static_cast<int32_t>(std::strtol(item.c_str() + i, &endPtr, 0));
                }
                w.chainOffsets.push_back(tailOff);
            }
            out.push_back(std::move(w));
        }
        return out;
    }

    void sampleBasaraPeeks(const uint8_t *rdram, uint64_t tick)
    {
        if (!rdram)
            return;
        static std::vector<BasaraPeekWatch> s_watches = parseBasaraPeekEnv();
        if (s_watches.empty())
            return;

        auto readU32 = [rdram](uint32_t addr, uint32_t &val) -> bool
        {
            const uint32_t phys = addr & 0x1FFFFFFFu;
            if (phys > PS2_RAM_SIZE - sizeof(uint32_t))
            {
                val = 0u;
                return false;
            }
            std::memcpy(&val, rdram + phys, sizeof(uint32_t));
            return true;
        };

        for (auto &w : s_watches)
        {
            uint32_t curAddr = w.baseAddr;
            uint32_t val = 0u;
            bool ok = true;
            if (w.chainOffsets.empty())
            {
                ok = readU32(curAddr, val);
            }
            else
            {
                for (size_t step = 0; step + 1u < w.chainOffsets.size(); ++step)
                {
                    uint32_t ptr = 0u;
                    if (!readU32(static_cast<uint32_t>(static_cast<int32_t>(curAddr) + w.chainOffsets[step]), ptr) || ptr == 0u)
                    {
                        ok = false;
                        break;
                    }
                    curAddr = ptr;
                }
                if (ok)
                {
                    ok = readU32(static_cast<uint32_t>(static_cast<int32_t>(curAddr) + w.chainOffsets.back()), val);
                }
            }
            if (!ok)
                continue;
            if (!w.initialized || val != w.lastVal)
            {
                std::lock_guard<std::mutex> lock(g_stackGuardLogMutex);
                std::cerr << "[peek] tick=" << std::dec << tick << " " << w.raw
                          << "=0x" << std::hex << val;
                if (w.initialized)
                {
                    std::cerr << " (was 0x" << w.lastVal << ")";
                }
                std::cerr << std::dec << std::endl;
                w.lastVal = val;
                w.initialized = true;
            }
        }
    }
}

void ps2ArmZeroPageGuard(bool armed) noexcept
{
    g_zeroPageGuardArmed.store(armed, std::memory_order_release);
}

void ps2SampleBasaraPeeks(const uint8_t *rdram, uint64_t tick)
{
    sampleBasaraPeeks(rdram, tick);
}

void ps2CheckStackAndZeroPageGuard(const uint8_t *rdram,
                                   const R5900Context *ctx,
                                   int threadId,
                                   uint64_t vsyncTick,
                                   const char *whereTag)
{
    if (!isBasaraStackGuardActive())
    {
        return;
    }

    auto emitReport = [&](const char *kind, uint32_t badAddr, uint32_t extraWord)
    {
        const uint32_t idx = g_stackGuardReportCount.fetch_add(1u, std::memory_order_relaxed);
        if (idx >= 24u)
        {
            return;
        }
        std::ostringstream oss;
        oss << "[stack-guard:" << kind << "] #" << idx
            << " where=" << (whereTag ? whereTag : "?")
            << " tid=" << threadId
            << " tick=" << vsyncTick
            << " addr=0x" << std::hex << badAddr
            << " extra=0x" << extraWord;
        if (ctx)
        {
            oss << " pc=0x" << ctx->pc
                << " ra=0x" << getRegU32(ctx, 31)
                << " sp=0x" << getRegU32(ctx, 29)
                << " gp=0x" << getRegU32(ctx, 28)
                << " v0=0x" << getRegU32(ctx, 2)
                << " v1=0x" << getRegU32(ctx, 3)
                << " a0=0x" << getRegU32(ctx, 4)
                << " a1=0x" << getRegU32(ctx, 5)
                << " a2=0x" << getRegU32(ctx, 6)
                << " a3=0x" << getRegU32(ctx, 7)
                << " s0=0x" << getRegU32(ctx, 16)
                << " s1=0x" << getRegU32(ctx, 17)
                << " s7=0x" << getRegU32(ctx, 23)
                << " fp=0x" << getRegU32(ctx, 30);
        }
        if (rdram)
        {
            uint32_t zp[8]{};
            std::memcpy(zp, rdram, sizeof(zp));
            oss << " zp[0..1c]=["
                << "0x" << zp[0] << ",0x" << zp[1] << ",0x" << zp[2] << ",0x" << zp[3]
                << ",0x" << zp[4] << ",0x" << zp[5] << ",0x" << zp[6] << ",0x" << zp[7] << "]";
            uint32_t hi[4]{};
            std::memcpy(hi, rdram + (PS2_RAM_SIZE - sizeof(hi)), sizeof(hi));
            oss << " top[1fffff0..c]=[0x" << hi[0] << ",0x" << hi[1] << ",0x" << hi[2] << ",0x" << hi[3] << "]";
        }
        oss << " trace=" << formatDispatchHistory() << std::dec;
        std::lock_guard<std::mutex> lock(g_stackGuardLogMutex);
        std::cerr << oss.str() << std::endl;
        ps2x::bug_catcher::reportAutoAnomaly(
            ps2x::bug_catcher::TriggerKind::StackGuard,
            (static_cast<uint64_t>(ctx ? ctx->pc : 0u) << 32) ^ badAddr,
            oss.str());
    };

    if (rdram && g_zeroPageGuardArmed.load(std::memory_order_acquire))
    {
        const uint64_t *words = reinterpret_cast<const uint64_t *>(rdram);
        for (uint32_t i = 0u; i < 32u; ++i) // 0x00000000 .. 0x000000FF
        {
            if (words[i] != 0ull)
            {
                static std::atomic<bool> s_zeroPageReported{false};
                if (!s_zeroPageReported.exchange(true, std::memory_order_acq_rel))
                {
                    emitReport("zero-page", i * 8u, static_cast<uint32_t>(words[i]));
                }
                break;
            }
        }
    }

    if (ctx)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        if (ra != 0u)
        {
            const uint32_t raPhys = ra & 0x1FFFFFFFu;
            if ((ra & 3u) != 0u || raPhys < 0x00080000u || raPhys >= PS2_RAM_SIZE)
            {
                emitReport("bad-ra", ra, ctx->pc);
            }
        }
        if (threadId > 0)
        {
            const uint32_t sp = getRegU32(ctx, 29);
            const bool isSpr = (sp >= 0x70000000u && sp <= 0x70004000u);
            const uint32_t spPhys = (sp == PS2_RAM_SIZE) ? PS2_RAM_SIZE : (sp & 0x1FFFFFFFu);
            if (!isSpr && ((sp & 7u) != 0u || spPhys < 0x00080000u || spPhys > PS2_RAM_SIZE))
            {
                emitReport("bad-sp", sp, ctx->pc);
            }
        }
    }
}

void ps2PushDispatchPc(uint32_t pc)
{
    pushDispatchPc(pc);
}

PS2Runtime::RecompiledFunction PS2Runtime::findFunction(uint32_t address)
{
    uint32_t slot = 0u;
    if (generatedFunctionTableSlot(address, slot))
    {
        RecompiledFunction fn = g_ps2RecompiledFunctionTable[slot];
        if (fn != nullptr)
        {
            if (g_ps2DispatchHistoryEnabled)
            {
                pushDispatchPc(address);
            }
            return fn;
        }
    }
    return nullptr;
}

PS2Runtime::RecompiledFunction PS2Runtime::lookupFunction(uint32_t address)
{
    if (g_ps2DispatchHistoryEnabled)
    {
        pushDispatchPc(address);
    }

    uint32_t slot = 0u;
    if (generatedFunctionTableSlot(address, slot))
    {
        RecompiledFunction fn = g_ps2RecompiledFunctionTable[slot];
        if (fn != nullptr)
        {
            return fn;
        }
    }

    std::cerr << "Error: No exact recompiled function for guest PC 0x" << std::hex << address
              << " tableBase=0x" << g_ps2RecompiledFunctionTableBase
              << " tableEnd=0x" << g_ps2RecompiledFunctionTableEnd
              << " codeRegion=" << (m_memory.isCodeAddress(address) ? "yes" : "no")
              << " trace=" << formatDispatchHistory()
              << std::dec << std::endl;

    static RecompiledFunction missingFunction = [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t badPc = ctx->pc;
        runtime->reportMissingFunction(rdram,
                                       ctx,
                                       badPc,
                                       0u,
                                       PS2Runtime::GuestBranchKind::IndirectJump,
                                       "dispatch");
    };

    return missingFunction;
}

void PS2Runtime::setMissingFunctionPolicy(MissingFunctionPolicy policy)
{
    m_missingFunctionPolicy.store(static_cast<uint32_t>(policy), std::memory_order_release);
}

PS2Runtime::MissingFunctionPolicy PS2Runtime::missingFunctionPolicy() const
{
    return static_cast<MissingFunctionPolicy>(m_missingFunctionPolicy.load(std::memory_order_acquire));
}

void PS2Runtime::resetMissingFunctionReportOnce()
{
    m_missingFunctionReported.store(false, std::memory_order_release);
}

void PS2Runtime::reportMissingFunction(uint8_t *rdram,
                                       R5900Context *ctx,
                                       uint32_t targetPc,
                                       uint32_t sourcePc,
                                       GuestBranchKind kind,
                                       const char *debugName)
{
    const MissingFunctionPolicy policy = missingFunctionPolicy();
    const bool firstReport = !m_missingFunctionReported.exchange(true, std::memory_order_acq_rel);

    const uint32_t pc = ctx->pc;
    const uint32_t ra = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[31], 0));
    const uint32_t sp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[29], 0));
    const uint32_t gp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[28], 0));
    const uint32_t a0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[4], 0));
    const uint32_t a1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[5], 0));
    const uint32_t a2 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[6], 0));
    const uint32_t a3 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[7], 0));
    const uint32_t s0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[16], 0));
    const uint32_t s1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[17], 0));
    const uint32_t v0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[2], 0));
    const uint32_t v1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[3], 0));

    auto readGuestU32At = [rdram](uint32_t addr, uint32_t &out) -> bool
    {
        // TODO this !rdram exist only because of test fix those test later
        if (!rdram || addr > PS2_RAM_SIZE - sizeof(uint32_t))
        {
            out = 0u;
            return false;
        }

        std::memcpy(&out, rdram + addr, sizeof(uint32_t));
        return true;
    };

    auto readGuestU32Offset = [&readGuestU32At](uint32_t base, uint32_t offset, uint32_t &out) -> bool
    {
        if (base > PS2_RAM_SIZE - sizeof(uint32_t) || offset > PS2_RAM_SIZE - sizeof(uint32_t) - base)
        {
            out = 0u;
            return false;
        }

        return readGuestU32At(base + offset, out);
    };

    uint32_t a0Word0 = 0u;
    uint32_t a0Word4 = 0u;
    uint32_t a0Word8 = 0u;
    uint32_t a0WordC = 0u;
    const bool a0Readable =
        readGuestU32Offset(a0, 0x00u, a0Word0) &&
        readGuestU32Offset(a0, 0x04u, a0Word4) &&
        readGuestU32Offset(a0, 0x08u, a0Word8) &&
        readGuestU32Offset(a0, 0x0cu, a0WordC);

    uint32_t s0Word0 = 0u;
    uint32_t s0Word4 = 0u;
    uint32_t s0Word8 = 0u;
    uint32_t s0WordC = 0u;
    const bool s0Readable =
        readGuestU32Offset(s0, 0x00u, s0Word0) &&
        readGuestU32Offset(s0, 0x04u, s0Word4) &&
        readGuestU32Offset(s0, 0x08u, s0Word8) &&
        readGuestU32Offset(s0, 0x0cu, s0WordC);

    uint32_t recordWord0 = 0u;
    uint32_t recordWord4 = 0u;
    uint32_t recordWord8 = 0u;
    uint32_t recordWordC = 0u;
    const bool recordReadable =
        s0Readable && s0Word4 != 0u &&
        readGuestU32Offset(s0Word4, 0x00u, recordWord0) &&
        readGuestU32Offset(s0Word4, 0x04u, recordWord4) &&
        readGuestU32Offset(s0Word4, 0x08u, recordWord8) &&
        readGuestU32Offset(s0Word4, 0x0cu, recordWordC);

    uint32_t vtableSlot0 = 0u;
    uint32_t vtableSlot4 = 0u;
    uint32_t vtableSlot8 = 0u;
    uint32_t vtableSlotC = 0u;
    const bool vtableReadable =
        a0Readable && a0Word0 != 0u &&
        readGuestU32Offset(a0Word0, 0x00u, vtableSlot0) &&
        readGuestU32Offset(a0Word0, 0x04u, vtableSlot4) &&
        readGuestU32Offset(a0Word0, 0x08u, vtableSlot8) &&
        readGuestU32Offset(a0Word0, 0x0cu, vtableSlotC);

    if (firstReport)
    {
        std::ostringstream oss;
        oss << "[guest-branch:missing-target] kind=" << describeGuestBranchKind(kind)
            << " op=" << (debugName ? debugName : "<unknown>")
            << " source=0x" << std::hex << sourcePc
            << " target=0x" << targetPc
            << " pc=0x" << pc
            << " ra=0x" << ra
            << " sp=0x" << sp
            << " gp=0x" << gp
            << " a0=0x" << a0
            << " a1=0x" << a1
            << " a2=0x" << a2
            << " a3=0x" << a3
            << " s0=0x" << s0
            << " s1=0x" << s1
            << " v0=0x" << v0
            << " v1=0x" << v1;
        // GOW-Port (zzz-327): include $s2-$s7 and first two words they point to.
        for (int reg = 18; reg <= 23; ++reg)
        {
            const uint32_t value = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[reg], 0)) : 0u;
            uint32_t word0 = 0u, word4 = 0u;
            oss << " s" << std::dec << (reg - 16) << "=0x" << std::hex << value;
            if (readGuestU32Offset(value, 0x00u, word0) && readGuestU32Offset(value, 0x04u, word4))
            {
                oss << "[0x" << word0 << ",0x" << word4 << "]";
            }
        }
        oss << " a0Readable=" << (a0Readable ? "yes" : "no")
            << " a0[0]=0x" << a0Word0
            << " a0[4]=0x" << a0Word4
            << " a0[8]=0x" << a0Word8
            << " a0[c]=0x" << a0WordC
            << " s0Readable=" << (s0Readable ? "yes" : "no")
            << " s0[0]=0x" << s0Word0
            << " s0[4]=0x" << s0Word4
            << " s0[8]=0x" << s0Word8
            << " s0[c]=0x" << s0WordC
            << " recordReadable=" << (recordReadable ? "yes" : "no")
            << " record[0]=0x" << recordWord0
            << " record[4]=0x" << recordWord4
            << " record[8]=0x" << recordWord8
            << " record[c]=0x" << recordWordC
            << " vtableReadable=" << (vtableReadable ? "yes" : "no")
            << " vtbl[0]=0x" << vtableSlot0
            << " vtbl[4]=0x" << vtableSlot4
            << " vtbl[8]=0x" << vtableSlot8
            << " vtbl[c]=0x" << vtableSlotC
            << " codeRegion=" << (m_memory.isCodeAddress(targetPc) ? "yes" : "no")
            << " policy=" << static_cast<uint32_t>(policy)
            << " trace=" << formatDispatchHistory()
            << std::dec;

        static std::mutex s_missingFunctionLogMutex;
        {
            std::lock_guard<std::mutex> lock(s_missingFunctionLogMutex);
            std::cerr << oss.str() << std::endl;
        }
        ps2x::bug_catcher::reportAutoAnomaly(
            ps2x::bug_catcher::TriggerKind::MissingTarget,
            (static_cast<uint64_t>(sourcePc) << 32) ^ targetPc,
            oss.str());
    }

    if (firstReport && policy == MissingFunctionPolicy::BreakOnce)
    {
#if defined(_MSC_VER)
        __debugbreak();
#endif // TODO others breakpoints
    }

    if (ctx)
    {
        ctx->pc = targetPc;
    }

    if (policy == MissingFunctionPolicy::Stop)
    {
        requestStop();
    }
}

const char *ps2DispatchHistoryText()
{
    static thread_local std::string text;
    text = formatDispatchHistory();
    return text.c_str();
}

namespace
{
    struct Cop0CountClock
    {
        uint64_t tscBase = 0;
        uint64_t scale64 = 0;
        double eeCyclesPerTick = 0.0;
        bool useFixed64 = false;

        Cop0CountClock()
        {
            const auto t0 = std::chrono::steady_clock::now();
            const uint64_t c0 = __rdtsc();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            const auto t1 = std::chrono::steady_clock::now();
            const uint64_t c1 = __rdtsc();
            const double seconds = std::chrono::duration<double>(t1 - t0).count();
            const double tscHz = (c1 > c0 && seconds > 0.0) ? static_cast<double>(c1 - c0) / seconds : 3.0e9;
            eeCyclesPerTick = 294912000.0 / tscHz;
            tscBase = c1;
            if (eeCyclesPerTick > 0.0 && eeCyclesPerTick < 1.0)
            {
                scale64 = static_cast<uint64_t>(std::ldexp(eeCyclesPerTick, 64));
                useFixed64 = true;
            }
        }
    };

    const Cop0CountClock g_cop0CountClock;
}

void ps2UpdateCop0Count(R5900Context *ctx)
{
    if (!ctx)
    {
        return;
    }
    const uint64_t dt = __rdtsc() - g_cop0CountClock.tscBase;
    uint32_t scaledCount = 0u;
    if (g_cop0CountClock.useFixed64)
    {
#if defined(_MSC_VER)
        scaledCount = static_cast<uint32_t>(__umulh(dt, g_cop0CountClock.scale64));
#else
        scaledCount = static_cast<uint32_t>((static_cast<unsigned __int128>(dt) * g_cop0CountClock.scale64) >> 64);
#endif
    }
    else
    {
        scaledCount = static_cast<uint32_t>(static_cast<uint64_t>(static_cast<double>(dt) * g_cop0CountClock.eeCyclesPerTick));
    }
    ctx->cop0_count = scaledCount;
}

bool PS2Runtime::dispatchGuestBranchTail(uint8_t *rdram,
                                         R5900Context *ctx,
                                         uint32_t targetPc,
                                         uint32_t sourcePc,
                                         uint32_t fallthroughPc,
                                         GuestBranchKind kind,
                                         const char *debugName)
{
    // Self-modifying / SN-Systems SNR2 overlay relocation support:
    // Main ELF contains `jal 0x0` placeholders patched in-place in RDRAM by the overlay loader.
    if (targetPc == 0u && rdram && sourcePc != 0u &&
        (kind == GuestBranchKind::DirectCall || kind == GuestBranchKind::DirectJump))
    {
        const uint32_t phys = sourcePc & PS2_RAM_MASK;
        if (phys + sizeof(uint32_t) <= PS2_RAM_SIZE)
        {
            uint32_t liveInsn = 0u;
            std::memcpy(&liveInsn, rdram + phys, sizeof(liveInsn));
            const uint32_t op = (liveInsn >> 26) & 0x3Fu;
            if (op == 0x03u || op == 0x02u) // JAL or J
            {
                const uint32_t patchedTarget = ((sourcePc + 4u) & 0xF0000000u) | ((liveInsn & 0x03FFFFFFu) << 2);
                if (patchedTarget != 0u)
                {
                    static const bool s_perfLog = []()
                    {
                        const char *env = std::getenv("BASARA_PERF");
                        return env != nullptr && env[0] != '\0' && env[0] != '0';
                    }();
                    static std::atomic<uint32_t> s_relocLogCount{0u};
                    if (s_perfLog && s_relocLogCount.fetch_add(1u, std::memory_order_relaxed) < 32u)
                    {
                        std::cerr << "[reloc-jal] live patched call at source=0x" << std::hex << sourcePc
                                  << " -> target=0x" << patchedTarget << std::dec << std::endl;
                    }
                    targetPc = patchedTarget;
                }
            }
        }
    }

    ctx->pc = targetPc;
    const bool isCall = (kind == GuestBranchKind::DirectCall || kind == GuestBranchKind::IndirectCall);

    RecompiledFunction targetFn = nullptr;
    if ((targetPc & 3u) == 0u &&
        targetPc >= g_ps2RecompiledFunctionTableBase &&
        targetPc < g_ps2RecompiledFunctionTableEnd)
    {
        const uint32_t slot = (targetPc - g_ps2RecompiledFunctionTableBase) >> 2;
        if (slot < g_ps2RecompiledFunctionTableSlotCount)
        {
            targetFn = g_ps2RecompiledFunctionTable[slot];
        }
    }

    if (!isCall)
    {
        if (targetFn == nullptr && !ps2_interpreter::canInterpret(targetPc))
        {
            reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);
        }

        ctx->pc = targetPc;
        return false;
    }

    if (targetFn == nullptr)
    {
        if (ps2_interpreter::canInterpret(targetPc))
        {
            // Unwind to the EE scheduler, which runs dynamic/overlay code in the fallback R5900 interpreter;
            // the callee's "jr $ra" then resumes this caller at its registered return address.
            ctx->pc = targetPc;
            return false;
        }

        reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);

        const MissingFunctionPolicy policy = missingFunctionPolicy();

        if (policy == MissingFunctionPolicy::SkipCallDebug && isCall)
        {
            ctx->pc = fallthroughPc;
            return true;
        }

        if (policy == MissingFunctionPolicy::ContinueToTarget)
        {
            ctx->pc = targetPc;
            // if you need the app to keep open to open debug pannel change this to false
            return false;
        }

        return false;
    }

    if (g_ps2DispatchHistoryEnabled)
    {
        pushDispatchPc(targetPc);
    }
    const uint32_t entryPc = ctx->pc;
    targetFn(rdram, ctx, this);
    if (isBasaraStackGuardActive())
    {
        const int tid = m_eeScheduler ? m_eeScheduler->currentThreadId() : 0;
        const uint64_t tick = m_eeScheduler ? m_eeScheduler->currentVSyncTick() : 0u;
        ps2CheckStackAndZeroPageGuard(rdram, ctx, tid, tick, "dispatchTail");
    }

    if (isStopRequested() || ctx->pc == 0u)
    {
        return false;
    }

    // Patch 0054: a checkpoint answered "due" somewhere below: ctx->pc is where the guest resumes,
    // not the callee's return, even when it equals this callee's entry.
    if (m_eeScheduler && m_eeScheduler->unwinding())
    {
        return false;
    }

    if (ctx->pc == entryPc)
    {
        ctx->pc = fallthroughPc;
    }

    return ctx->pc == fallthroughPc;
}

void PS2Runtime::SignalException(R5900Context *ctx, PS2Exception exception)
{
    if (exception == EXCEPTION_INTEGER_OVERFLOW)
    {
        HandleIntegerOverflow(ctx);
        return;
    }

    raiseCop0Exception(ctx, static_cast<uint32_t>(exception),
                       exception == EXCEPTION_TLB_REFILL);
}

void PS2Runtime::executeVU0Microprogram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    (void)rdram;

    uint8_t *const vu0Code = m_memory.getVU0Code();
    uint8_t *const vu0Data = m_memory.getVU0Data();
    const uint32_t startPC = address & ~0x7u;

    if (!vu0Code || !vu0Data || startPC + 8u > PS2_VU0_CODE_SIZE)
    {
        seedVu0IdleSuccess(ctx);
        return;
    }

    copyVu0ContextToState(ctx, m_vu0.state());
    m_vu0.execute(vu0Code, PS2_VU0_CODE_SIZE,
                  vu0Data, PS2_VU0_DATA_SIZE,
                  m_gs, &m_memory,
                  startPC, 0u, ctx->vu0_itop, 4096);
    copyVu0StateToContext(m_vu0.state(), ctx);
}

void PS2Runtime::vu0StartMicroProgram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    // VCALLMS and VCALLMSR both route here.
    executeVU0Microprogram(rdram, ctx, address);
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx)
{
    handleSyscall(rdram, ctx, 0);
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx, uint32_t encodedSyscallId)
{
    if (ctx->in_delay_slot)
    {
        throw std::runtime_error("Attempted to execute a syscall inside a branch delay slot! "
                                 "This breaks the atomic basic block model and is structurally unsupported by the emulator.");
    }

    const uint32_t syscallId = (encodedSyscallId != 0u)
                                   ? encodedSyscallId
                                   : getRegU32(ctx, 3); // $v1 / $3 is the EE kernel syscall number

    if (ps2_syscalls::dispatchNumericSyscall(syscallId, rdram, ctx, this))
    {
        return;
    }

    // God help you
    ps2_syscalls::TODO(rdram, ctx, this, encodedSyscallId);
}

void PS2Runtime::handleBreak(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_BREAKPOINT);
}

void PS2Runtime::drainCompletedDmacHandlers(uint8_t *rdram)
{
    for (uint32_t cause : m_memory.consumeCompletedDmacCauses())
    {
        ps2_syscalls::dispatchDmacHandlersForCause(rdram, this, cause);
    }
}

void PS2Runtime::handleTrap(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_TRAP);
}

void PS2Runtime::handleTLBR(uint8_t *rdram, R5900Context *ctx)
{
    uint32_t vpn = 0;
    uint32_t pfn = 0;
    uint32_t mask = 0;
    bool valid = false;

    const uint32_t index = ctx->cop0_index & 0x3Fu;
    if (!m_memory.tlbRead(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Preserve low ASID bits in EntryHi.
    ctx->cop0_entryhi = (ctx->cop0_entryhi & 0x00000FFFu) | (vpn & 0xFFFFF000u);
    ctx->cop0_entrylo0 = (ctx->cop0_entrylo0 & ~0x03FFFFC2u) |
                         ((pfn & 0x000FFFFFu) << 6) |
                         (valid ? 0x2u : 0u);
    ctx->cop0_pagemask = mask & 0x01FFE000u;
}

void PS2Runtime::handleTLBWI(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t index = ctx->cop0_index & 0x3Fu;
    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
    }
}

void PS2Runtime::handleTLBWR(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t entryCount = static_cast<uint32_t>(m_memory.tlbEntryCount());
    if (entryCount == 0)
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    const uint32_t wired = std::min(ctx->cop0_wired, entryCount - 1);
    uint32_t random = ctx->cop0_random % entryCount;
    if (random < wired)
    {
        random = wired;
    }

    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(random, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Keep COP0 bookkeeping in sync with the selected slot.
    ctx->cop0_index = (ctx->cop0_index & ~0x3Fu) | (random & 0x3Fu);
    ctx->cop0_random = (random <= wired) ? (entryCount - 1) : (random - 1);
}

void PS2Runtime::handleTLBP(uint8_t *rdram, R5900Context *ctx)
{
    const int32_t index = m_memory.tlbProbe(ctx->cop0_entryhi & 0xFFFFF000u);
    if (index >= 0)
    {
        ctx->cop0_index = (ctx->cop0_index & ~0x8000003Fu) |
                          (static_cast<uint32_t>(index) & 0x3Fu);
    }
    else
    {
        // MIPS sets probe failure bit (P) in Index[31].
        ctx->cop0_index |= 0x80000000u;
    }
}

void PS2Runtime::clearLLBit(R5900Context *ctx)
{
    // LL/SC reservation is tracked separately from COP0 Status.
    ctx->llbit = 0;
    ctx->lladdr = 0;
}

uint32_t PS2Runtime::alignGuestHeapValue(uint32_t value, uint32_t alignment)
{
    if (alignment == 0)
    {
        return value;
    }

    const uint32_t mask = alignment - 1u;
    if (value > (std::numeric_limits<uint32_t>::max() - mask))
    {
        return std::numeric_limits<uint32_t>::max();
    }
    return (value + mask) & ~mask;
}

bool PS2Runtime::isGuestHeapAlignmentValid(uint32_t alignment)
{
    return alignment != 0u && (alignment & (alignment - 1u)) == 0u;
}

uint32_t PS2Runtime::normalizeGuestHeapAlignment(uint32_t alignment)
{
    if (!isGuestHeapAlignmentValid(alignment))
    {
        return kGuestHeapDefaultAlignment;
    }
    return std::max(alignment, kGuestHeapDefaultAlignment);
}

uint32_t PS2Runtime::clampGuestHeapBase(uint32_t guestBase) const
{
    uint32_t normalized = guestBase;
    if (normalized < kRuntimeAllocatorBase || normalized >= kRuntimeAllocatorEnd)
    {
        normalized = kRuntimeAllocatorBase;
    }
    return normalized;
}

uint32_t PS2Runtime::clampGuestHeapLimit(uint32_t guestLimit) const
{
    if (guestLimit <= kRuntimeAllocatorBase || guestLimit > kRuntimeAllocatorEnd)
    {
        return kRuntimeAllocatorEnd;
    }
    return guestLimit;
}

void PS2Runtime::resetGuestHeapLocked(uint32_t guestBase, uint32_t guestLimit)
{
    uint32_t base = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    uint32_t limit = clampGuestHeapLimit(guestLimit);
    if (base == 0u)
    {
        const uint32_t fallbackBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kRuntimeAllocatorBase;
        base = alignGuestHeapValue(clampGuestHeapBase(fallbackBase), kGuestHeapDefaultAlignment);
    }

    if (limit <= base)
    {
        base = alignGuestHeapValue(clampGuestHeapBase(m_guestHeapSuggestedBase), kGuestHeapDefaultAlignment);
        limit = clampGuestHeapLimit(0u);
    }

    if (limit <= base)
    {
        base = 0u;
        limit = 0u;
    }

    m_guestHeapBlocks.clear();
    if (limit > base)
    {
        m_guestHeapBlocks.push_back({base, limit - base, true});
    }

    m_guestHeapBase = base;
    m_guestHeapEnd = base;
    m_guestHeapLimit = limit;
    m_guestHeapConfigured = true;
}

void PS2Runtime::ensureGuestHeapInitializedLocked()
{
    if (m_guestHeapConfigured)
    {
        return;
    }

    const uint32_t suggested = (m_guestHeapSuggestedBase == 0u) ? kRuntimeAllocatorBase : m_guestHeapSuggestedBase;
    resetGuestHeapLocked(suggested, clampGuestHeapLimit(0u));
}

int32_t PS2Runtime::findGuestHeapBlockIndexLocked(uint32_t guestAddr) const
{
    const uint32_t normalizedAddr = guestAddr & PS2_RAM_MASK;
    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock &block = m_guestHeapBlocks[i];
        if (!block.free && block.addr == normalizedAddr)
        {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

uint32_t PS2Runtime::allocateGuestBlockLocked(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    if (size > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock block = m_guestHeapBlocks[i];
        if (!block.free)
        {
            continue;
        }

        const uint64_t blockStart = block.addr;
        const uint64_t blockEnd = blockStart + static_cast<uint64_t>(block.size);
        const uint32_t alignedAddr = alignGuestHeapValue(block.addr, normalizedAlignment);
        if (alignedAddr < block.addr)
        {
            continue;
        }

        const uint64_t alignedStart = alignedAddr;
        if (alignedStart > blockEnd)
        {
            continue;
        }

        const uint64_t allocEnd = alignedStart + static_cast<uint64_t>(allocSize);
        if (allocEnd > blockEnd)
        {
            continue;
        }

        const uint32_t prefixSize = static_cast<uint32_t>(alignedStart - blockStart);
        const uint32_t suffixSize = static_cast<uint32_t>(blockEnd - allocEnd);

        std::vector<GuestHeapBlock> replacement;
        replacement.reserve(3);
        if (prefixSize > 0u)
        {
            replacement.push_back({block.addr, prefixSize, true});
        }
        replacement.push_back({alignedAddr, allocSize, false});
        if (suffixSize > 0u)
        {
            replacement.push_back({static_cast<uint32_t>(allocEnd), suffixSize, true});
        }

        m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
        m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i),
                                 replacement.begin(),
                                 replacement.end());

        m_guestHeapEnd = std::max(m_guestHeapEnd, static_cast<uint32_t>(allocEnd));
        return alignedAddr;
    }

    return 0u;
}

void PS2Runtime::coalesceGuestHeapLocked()
{
    if (m_guestHeapBlocks.empty())
    {
        return;
    }

    size_t i = 1;
    while (i < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &prev = m_guestHeapBlocks[i - 1];
        GuestHeapBlock &curr = m_guestHeapBlocks[i];
        const uint64_t prevEnd = static_cast<uint64_t>(prev.addr) + static_cast<uint64_t>(prev.size);
        if (prev.free && curr.free && prevEnd == curr.addr)
        {
            prev.size += curr.size;
            m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void PS2Runtime::freeGuestBlockLocked(uint32_t guestAddr)
{
    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return;
    }

    m_guestHeapBlocks[static_cast<size_t>(index)].free = true;
    coalesceGuestHeapLocked();
}

void PS2Runtime::configureGuestHeap(uint32_t guestBase, uint32_t guestLimit)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    uint32_t normalizedBase = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    if (normalizedBase == 0u)
    {
        normalizedBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kRuntimeAllocatorBase;
    }
    m_guestHeapSuggestedBase = normalizedBase;
    resetGuestHeapLocked(normalizedBase, guestLimit);
}

uint32_t PS2Runtime::guestMalloc(uint32_t size, uint32_t alignment)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    return allocateGuestBlockLocked(size, alignment);
}

uint32_t PS2Runtime::guestCalloc(uint32_t count, uint32_t size, uint32_t alignment)
{
    if (count == 0u || size == 0u)
    {
        return 0u;
    }
    if (count > (std::numeric_limits<uint32_t>::max() / size))
    {
        return 0u;
    }

    const uint32_t totalSize = count * size;
    const uint32_t guestAddr = guestMalloc(totalSize, alignment);
    if (guestAddr != 0u)
    {
        uint8_t *rdram = m_memory.getRDRAM();
        if (rdram)
        {
            uint32_t physAddr = guestAddr & PS2_RAM_MASK;
            if (physAddr + totalSize <= PS2_RAM_SIZE)
                std::memset(rdram + physAddr, 0, totalSize);
        }
    }

    return guestAddr;
}

uint32_t PS2Runtime::guestRealloc(uint32_t guestAddr, uint32_t newSize, uint32_t alignment)
{
    if (guestAddr == 0u)
    {
        return guestMalloc(newSize, alignment);
    }
    if (newSize == 0u)
    {
        guestFree(guestAddr);
        return 0u;
    }

    if (newSize > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t requestedSize = alignGuestHeapValue(newSize, kGuestHeapDefaultAlignment);

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();

    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return 0u;
    }

    const size_t blockIndex = static_cast<size_t>(index);
    const uint32_t oldAddr = m_guestHeapBlocks[blockIndex].addr;
    const uint32_t oldSize = m_guestHeapBlocks[blockIndex].size;

    if (requestedSize <= oldSize)
    {
        if (requestedSize < oldSize)
        {
            const uint32_t tailAddr = oldAddr + requestedSize;
            const uint32_t tailSize = oldSize - requestedSize;
            m_guestHeapBlocks[blockIndex].size = requestedSize;
            m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u),
                                     GuestHeapBlock{tailAddr, tailSize, true});
            coalesceGuestHeapLocked();
        }
        return oldAddr;
    }

    if (blockIndex + 1u < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &next = m_guestHeapBlocks[blockIndex + 1u];
        const uint64_t blockEnd = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].addr) +
                                  static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size);
        if (next.free && blockEnd == next.addr)
        {
            const uint64_t combined = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size) +
                                      static_cast<uint64_t>(next.size);
            if (combined >= requestedSize)
            {
                const uint32_t extraNeeded = requestedSize - m_guestHeapBlocks[blockIndex].size;
                m_guestHeapBlocks[blockIndex].size = requestedSize;
                if (next.size == extraNeeded)
                {
                    m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u));
                }
                else
                {
                    next.addr += extraNeeded;
                    next.size -= extraNeeded;
                }
                m_guestHeapEnd = std::max(m_guestHeapEnd, oldAddr + requestedSize);
                return oldAddr;
            }
        }
    }

    const uint32_t newAddr = allocateGuestBlockLocked(newSize, normalizedAlignment);
    if (newAddr == 0u)
    {
        return 0u;
    }

    uint8_t *rdram = m_memory.getRDRAM();
    if (rdram)
    {
        const uint32_t copyBytes = std::min(oldSize, newSize);
        uint32_t dstPhys = newAddr & PS2_RAM_MASK;
        uint32_t srcPhys = oldAddr & PS2_RAM_MASK;
        if (dstPhys + copyBytes <= PS2_RAM_SIZE && srcPhys + copyBytes <= PS2_RAM_SIZE)
            std::memmove(rdram + dstPhys, rdram + srcPhys, copyBytes);
    }

    freeGuestBlockLocked(oldAddr);
    return newAddr;
}

void PS2Runtime::guestFree(uint32_t guestAddr)
{
    if (guestAddr == 0u)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    freeGuestBlockLocked(guestAddr);
}

uint32_t PS2Runtime::guestHeapBase() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapBase : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapEnd() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapEnd : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapLimit() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapLimit : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::reserveAsyncCallbackStack(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
    uint32_t top = m_asyncCallbackStackTop;
    top &= ~(kGuestHeapDefaultAlignment - 1u);

    if (top <= allocSize)
    {
        std::cerr << "[ps2xRuntime] invocation stacks exhausted: asked 0x" << std::hex << allocSize
                  << " bytes (top=0x" << top << ")" << std::dec << std::endl;
        return 0u;
    }

    uint32_t base = top - allocSize;
    base &= ~(normalizedAlignment - 1u);
    if (base < m_asyncCallbackStackFloor || base >= top)
    {
        std::cerr << "[ps2xRuntime] invocation stacks exhausted: asked 0x" << std::hex << allocSize
                  << " bytes with 0x" << (m_asyncCallbackStackTop - kInvocationStackFloor)
                  << " left in 0x" << kInvocationStackFloor << "-0x" << kInvocationStackBase
                  << std::dec << std::endl;
        return 0u;
    }

    m_asyncCallbackStackTop = base;
    return top - 0x10u;
}

uint8_t PS2Runtime::Load8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read8(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint16_t PS2Runtime::Load16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read16(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint32_t PS2Runtime::Load32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read32(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint64_t PS2Runtime::Load64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read64(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

__m128i PS2Runtime::Load128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read128(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return _mm_setzero_si128();
    }
}

void PS2Runtime::Store8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint8_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 1u, value, 0u, "WRITE8", ctx);
    try
    {
        m_memory.write8(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint16_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 2u, value, 0u, "WRITE16", ctx);
    try
    {
        m_memory.write16(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint32_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 4u, value, 0u, "WRITE32", ctx);
    try
    {
        m_memory.write32(vaddr, value);
        drainCompletedDmacHandlers(rdram);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint64_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 8u, value, 0u, "WRITE64", ctx);
    try
    {
        m_memory.write64(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, __m128i value)
{
    alignas(16) uint64_t _parts[2];
    _mm_storeu_si128(reinterpret_cast<__m128i *>(_parts), value);
    ps2TraceGuestWrite(rdram, vaddr, 16u, _parts[0], _parts[1], "WRITE128", ctx);
    try
    {
        m_memory.write128(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::kickGifDmaChainFromMMIO(uint8_t *rdram,
                                         R5900Context *ctx,
                                         uint32_t dPcrValue,
                                         uint32_t dStatValue,
                                         uint32_t tadr,
                                         uint32_t chcr)
{
    constexpr uint32_t D_PCR = 0x1000E020u;
    constexpr uint32_t D_STAT = 0x1000E010u;
    constexpr uint32_t GIF_TADR = 0x1000A030u;
    constexpr uint32_t GIF_CHCR = 0x1000A000u;

    ps2TraceGuestWrite(rdram, D_PCR, 4u, dPcrValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_PCR, dPcrValue);
    ps2TraceGuestWrite(rdram, D_STAT, 4u, dStatValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_STAT, dStatValue);
    ps2TraceGuestWrite(rdram, GIF_TADR, 4u, tadr, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(GIF_TADR, tadr);
    ps2TraceGuestWrite(rdram, GIF_CHCR, 4u, chcr, 0u, "WRITE32", ctx);
    if (m_memory.tryProcessNativeGifImageUploadChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    if (m_memory.tryProcessNativeGifPackedChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    m_memory.writeIORegister(GIF_CHCR, chcr);
    m_memory.processPendingTransfers();
    drainCompletedDmacHandlers(rdram);
}

void PS2Runtime::requestStop()
{
    m_stopRequested.store(true, std::memory_order_relaxed);
    if (m_eeScheduler)
    {
        m_eeScheduler->requestStop();
    }
}

bool PS2Runtime::isStopRequested() const
{
    return m_stopRequested.load(std::memory_order_relaxed);
}

EeScheduler &PS2Runtime::eeScheduler()
{
    return *m_eeScheduler;
}

const EeScheduler &PS2Runtime::eeScheduler() const
{
    return *m_eeScheduler;
}

void PS2Runtime::postEeEvent(EeEvent event)
{
    m_eeScheduler->postEvent(event);
}

bool PS2Runtime::eeCheckpointDueFull(uint32_t cycles) noexcept
{
    return m_eeScheduler->checkpointDue(cycles);
}

[[noreturn]] void PS2Runtime::eeWaitVSyncTicks(uint32_t ticks, uint32_t resumePc)
{
    const uint64_t currentTick = m_eeScheduler->currentVSyncTick();
    const uint64_t waitTicks = std::max<uint64_t>(1u, ticks);
    m_eeScheduler->waitVSync(currentTick + waitTicks - 1u,
                             0,
                             [resumePc](R5900Context &context)
                             {
                                 context.pc = resumePc;
                             });
}

void PS2Runtime::addEeExitHandler(int threadId, uint32_t function, uint32_t argument)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers[threadId].push_back({function, argument});
}

std::vector<PS2Runtime::EeExitHandlerRegistration> PS2Runtime::takeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    auto it = m_eeExitHandlers.find(threadId);
    if (it == m_eeExitHandlers.end())
    {
        return {};
    }
    auto handlers = std::move(it->second);
    m_eeExitHandlers.erase(it);
    return handlers;
}

void PS2Runtime::removeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers.erase(threadId);
}

bool PS2Runtime::findEeSyscallOverride(uint32_t syscallNumber, uint32_t &handler) const
{
    std::lock_guard lock(m_eeKernelStateMutex);
    const auto it = m_eeSyscallOverrides.find(syscallNumber);
    if (it == m_eeSyscallOverrides.end())
    {
        return false;
    }
    handler = it->second;
    return true;
}

void PS2Runtime::setEeSyscallOverride(uint8_t *rdram, uint32_t syscallNumber, uint32_t handler)
{
    constexpr uint32_t kTableBase = 0x80011F80u & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
    const int64_t address = static_cast<int64_t>(kTableBase) + offset;

    std::lock_guard lock(m_eeKernelStateMutex);
    if (handler == 0u)
    {
        m_eeSyscallOverrides.erase(syscallNumber);
    }
    else
    {
        m_eeSyscallOverrides[syscallNumber] = handler;
    }
    if (!rdram || address < 0 || address + 4 > kMirrorLimit)
    {
        return;
    }
    const uint32_t guestAddress = static_cast<uint32_t>(address);
    std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
    if (handler == 0u)
    {
        m_eeSyscallMirrorAddresses.erase(guestAddress);
    }
    else
    {
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::initializeEeKernelState(uint8_t *rdram)
{
    if (!rdram)
    {
        return;
    }
    constexpr uint32_t kTableGuestBase = 0x80011F80u;
    constexpr uint32_t kTableBase = kTableGuestBase & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    constexpr uint32_t kProbeBase = 0x000002F0u;

    std::lock_guard lock(m_eeKernelStateMutex);
    for (const uint32_t address : m_eeSyscallMirrorAddresses)
    {
        const uint32_t zero = 0u;
        std::memcpy(rdram + address, &zero, sizeof(zero));
    }
    m_eeSyscallMirrorAddresses.clear();
    const uint32_t high = kTableGuestBase >> 16;
    const uint32_t low = kTableGuestBase & 0xFFFFu;
    std::memcpy(rdram + kProbeBase, &high, sizeof(high));
    std::memcpy(rdram + kProbeBase + 8u, &low, sizeof(low));
    m_eeSyscallMirrorAddresses.insert(kProbeBase);
    m_eeSyscallMirrorAddresses.insert(kProbeBase + 8u);

    for (const auto &[syscallNumber, handler] : m_eeSyscallOverrides)
    {
        const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
        const int64_t address = static_cast<int64_t>(kTableBase) + offset;
        if (address < 0 || address + 4 > kMirrorLimit)
        {
            continue;
        }
        const uint32_t guestAddress = static_cast<uint32_t>(address);
        std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::HandleIntegerOverflow(R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_INTEGER_OVERFLOW);
}

namespace ps2x::bug_catcher
{
    namespace
    {
        constexpr uint32_t kMaxAutoBundlesPerSession = 5u;
        constexpr int64_t kCooldownSeconds = 60;

        struct BugCatcherCoordinator
        {
            std::mutex mutex;
            std::atomic<PS2Runtime *> activeRuntime{nullptr};
            GsHwTelemetrySnapshot gsHw{};
            RuntimePerfTelemetrySnapshot perf{};
            std::array<std::chrono::steady_clock::time_point, static_cast<size_t>(TriggerKind::Count)> lastTrigger{};
            std::unordered_set<uint64_t> dedupSeen;
            uint32_t manualCount = 0u;
            uint32_t autoCount = 0u;
            std::string lastBundlePath;
            std::string lastReason;
            std::string lastError;

            bool hasPendingAutoScreenshot = false;
            std::filesystem::path pendingAutoPngPath;
            std::string pendingAutoToastText;

            struct PendingAsyncAnomaly
            {
                TriggerKind kind = TriggerKind::Manual;
                uint64_t dedupKey = 0u;
                std::string detail;
            };
            std::vector<PendingAsyncAnomaly> pendingAsyncAnomalies;

            std::string toastText;
            std::chrono::steady_clock::time_point toastUntil{};

            BugCatcherCoordinator()
            {
                const auto past = std::chrono::steady_clock::now() - std::chrono::seconds(kCooldownSeconds * 2);
                lastTrigger.fill(past);
            }
        };

        BugCatcherCoordinator &coord()
        {
            static BugCatcherCoordinator instance;
            return instance;
        }

        const char *bcPrimTypeName(GSPrimType type)
        {
            switch (type)
            {
            case GS_PRIM_POINT: return "POINT";
            case GS_PRIM_LINE: return "LINE";
            case GS_PRIM_LINESTRIP: return "LINE_STRIP";
            case GS_PRIM_TRIANGLE: return "TRI";
            case GS_PRIM_TRISTRIP: return "TRI_STRIP";
            case GS_PRIM_TRIFAN: return "TRI_FAN";
            case GS_PRIM_SPRITE: return "SPRITE";
            default: return "?";
            }
        }

        const char *bcEventKindName(GSDebugEventKind k)
        {
            switch (k)
            {
            case GSDebugEventKind::GifTag: return "GIF";
            case GSDebugEventKind::Register: return "REG";
            case GSDebugEventKind::Draw: return "DRAW";
            case GSDebugEventKind::Transfer: return "XFER";
            case GSDebugEventKind::Present: return "PRESENT";
            default: return "?";
            }
        }

        const char *bcThreadStatusName(EeThreadStatus s)
        {
            switch (s)
            {
            case EeThreadStatus::Running: return "RUN";
            case EeThreadStatus::Ready: return "READY";
            case EeThreadStatus::Waiting: return "WAIT";
            case EeThreadStatus::Suspended: return "SUSPEND";
            case EeThreadStatus::WaitingSuspended: return "WAITSUSP";
            case EeThreadStatus::Dormant: return "DORMANT";
            default: return "?";
            }
        }

        const char *bcWaitReasonName(EeWaitReason w)
        {
            switch (w)
            {
            case EeWaitReason::None: return "NONE";
            case EeWaitReason::Sleep: return "SLEEP";
            case EeWaitReason::Semaphore: return "SEMA";
            case EeWaitReason::EventFlag: return "EVENT";
            case EeWaitReason::VSync: return "VSYNC";
            case EeWaitReason::External: return "EXTERNAL";
            case EeWaitReason::Mpeg: return "MPEG";
            default: return "?";
            }
        }

        std::string formatTimestampNow()
        {
            const std::time_t nowSec = std::time(nullptr);
            std::tm tmBuf{};
#if defined(_WIN32)
            localtime_s(&tmBuf, &nowSec);
#else
            localtime_r(&nowSec, &tmBuf);
#endif
            char buf[32]{};
            std::snprintf(buf,
                          sizeof(buf),
                          "%04d%02d%02d_%02d%02d%02d",
                          tmBuf.tm_year + 1900,
                          tmBuf.tm_mon + 1,
                          tmBuf.tm_mday,
                          tmBuf.tm_hour,
                          tmBuf.tm_min,
                          tmBuf.tm_sec);
            return std::string(buf);
        }

        std::filesystem::path makeUniqueBundleDir(const std::string &prefix)
        {
            const std::filesystem::path base = basara::recomp_launcher::dataLogDir();
            std::error_code ec;
            std::filesystem::create_directories(base, ec);
            const std::string ts = formatTimestampNow();
            std::filesystem::path candidate = base / (prefix + "_" + ts);
            uint32_t suffix = 1u;
            while (std::filesystem::exists(candidate, ec) && suffix < 100u)
            {
                candidate = base / (prefix + "_" + ts + "_" + std::to_string(suffix));
                ++suffix;
            }
            std::filesystem::create_directories(candidate, ec);
            return candidate;
        }

        std::string hexPreviewBytes(const uint8_t *bytes, uint32_t sz)
        {
            if (!bytes || sz == 0u)
                return "-";
            const uint32_t n = std::min<uint32_t>(sz, 16u);
            std::ostringstream oss;
            oss << std::hex << std::setfill('0');
            for (uint32_t i = 0u; i < n; ++i)
            {
                if (i > 0u)
                    oss << ' ';
                oss << std::setw(2) << static_cast<unsigned int>(bytes[i]);
            }
            return oss.str();
        }

        void writeGsContextSection(std::ostream &out, const char *label, const GSContext &ctx)
        {
            out << label << "\n";
            out << "  FRAME   fbp=" << ctx.frame.fbp << " fbw=" << static_cast<unsigned>(ctx.frame.fbw)
                << " psm=0x" << std::hex << static_cast<unsigned>(ctx.frame.psm)
                << " fbmsk=0x" << ctx.frame.fbmsk << std::dec << "\n";
            out << "  ZBUF    zbp=" << ctx.zbuf.zbp << " psm=0x" << std::hex << static_cast<unsigned>(ctx.zbuf.psm)
                << std::dec << " zmask=" << (ctx.zbuf.zmask ? 1u : 0u) << "\n";
            out << "  SCISSOR x=" << ctx.scissor.x0 << ".." << ctx.scissor.x1
                << " y=" << ctx.scissor.y0 << ".." << ctx.scissor.y1 << "\n";
            out << "  TEX0    tbp0=" << ctx.tex0.tbp0 << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                << " psm=0x" << std::hex << static_cast<unsigned>(ctx.tex0.psm) << std::dec
                << " size=" << (1u << ctx.tex0.tw) << "x" << (1u << ctx.tex0.th)
                << " cbp=" << ctx.tex0.cbp << " cpsm=0x" << std::hex << static_cast<unsigned>(ctx.tex0.cpsm)
                << std::dec << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                << " tcc=" << static_cast<unsigned>(ctx.tex0.tcc) << "\n";
            out << "  TEST    0x" << std::hex << std::setw(16) << std::setfill('0') << ctx.test << std::setfill(' ')
                << " ALPHA=0x" << std::setw(16) << std::setfill('0') << ctx.alpha << std::setfill(' ')
                << " CLAMP=0x" << ctx.clamp << " FBA=0x" << ctx.fba << std::dec << "\n";
        }

        bool writeGsFullReport(const std::filesystem::path &path,
                               PS2Runtime &rt,
                               TriggerKind kind,
                               const std::string &detail,
                               const GsHwTelemetrySnapshot &gsHw,
                               uint32_t gsFrames,
                               uint64_t gsPackets,
                               const std::string &gsErr,
                               bool emergencyNoLock)
        {
            std::ofstream out(path, std::ios::out | std::ios::trunc);
            if (!out.is_open())
                return false;

            const GSRegisters &regs = rt.memory().gs();
            GSDebugSnapshot gs{};
            std::vector<GSDebugHistoryEntry> history;
            if (!emergencyNoLock)
            {
                gs = rt.gs().getDebugSnapshot();
                history = rt.gs().getDebugHistory();
            }

            out << "Basara2-NativePort GS Diagnostic Report\n";
            out << "trigger=" << triggerKindTag(kind) << "\n";
            out << "detail=" << detail << "\n";
            out << "capture.gs=" << (gsErr.empty() ? "OK" : gsErr)
                << " frames=" << gsFrames << " packets=" << gsPackets << "\n\n";

            out << "[Settings Snapshot]\n";
            out << "aspectMode=" << basara::settings::aspectMode()
                << " trueWidescreen3d=" << (basara::settings::trueWidescreen3d() ? 1 : 0)
                << " keepHud43=" << (basara::settings::keepHud43() ? 1 : 0)
                << " upscale=" << basara::settings::upscale()
                << " halfPixelBloom=" << (basara::settings::halfPixelBloom() ? 1 : 0)
                << " casSharpen=" << basara::settings::casSharpen()
                << " vsync=" << (basara::settings::vsync() ? 1 : 0)
                << " autoBugCapture=" << (basara::settings::autoBugCapture() ? 1 : 0) << "\n\n";

            out << "[GS HW Backend Cumulative Counters]\n";
            out << "draws=" << gsHw.draws
                << " batches=" << gsHw.batches
                << " shuffles=" << gsHw.shuffles
                << " skippedPsm=" << gsHw.skippedPsm
                << " skippedPrim=" << gsHw.skippedPrim
                << " unsupportedBlend=" << gsHw.unsupportedBlend
                << " softBlendBatches=" << gsHw.softBlendBatches << "\n";
            out << "ringWraps=" << gsHw.ringWraps
                << " ringStalls=" << gsHw.ringStalls
                << " oversizedBatches=" << gsHw.oversizedBatches
                << " barriers=" << gsHw.barriers
                << " zbpChanges=" << gsHw.zbpChanges
                << " zbpFallback=" << gsHw.zbpFallback
                << " depthTextures=" << gsHw.depthTextures << "\n";
            out << "texMB=" << std::fixed << std::setprecision(2) << (static_cast<double>(gsHw.textureBytes) / (1024.0 * 1024.0))
                << std::defaultfloat
                << " textureEvictions=" << gsHw.textureEvictions
                << " shaderErrors=" << gsHw.shaderErrors << "\n";
            if (!gsHw.lastSkipReason.empty())
                out << "lastSkipReason=" << gsHw.lastSkipReason << "\n";
            if (!gsHw.lastShaderError.empty())
                out << "lastShaderError=" << gsHw.lastShaderError << "\n";
            out << "\n";

            out << "[GS Private Registers]\n" << std::hex << std::setfill('0');
            out << "PMODE    0x" << std::setw(16) << regs.pmode << "\n";
            out << "SMODE2   0x" << std::setw(16) << regs.smode2 << "\n";
            out << "DISPFB1  0x" << std::setw(16) << regs.dispfb1 << "\n";
            out << "DISPLAY1 0x" << std::setw(16) << regs.display1 << "\n";
            out << "DISPFB2  0x" << std::setw(16) << regs.dispfb2 << "\n";
            out << "DISPLAY2 0x" << std::setw(16) << regs.display2 << "\n";
            out << "BGCOLOR  0x" << std::setw(16) << regs.bgcolor << "\n";
            out << "CSR      0x" << std::setw(16) << regs.csr.load(std::memory_order_acquire) << "\n";
            out << "IMR      0x" << std::setw(16) << regs.imr << "\n";
            out << "BUSDIR   0x" << std::setw(16) << regs.busdir << "\n";
            out << "SIGLBLID 0x" << std::setw(16) << regs.siglblid << "\n";
            out << std::dec << std::setfill(' ')
                << "vsyncTick=" << regs.vsyncTick.load(std::memory_order_acquire) << "\n\n";

            out << "[GS Draw & Presentation State]\n";
            out << "PRIM type=" << bcPrimTypeName(gs.prim.type)
                << " iip=" << gs.prim.iip << " tme=" << gs.prim.tme
                << " fge=" << gs.prim.fge << " abe=" << gs.prim.abe
                << " fst=" << gs.prim.fst << " ctxt=" << gs.prim.ctxt << "\n";
            out << "TEXA ta0=0x" << std::hex << static_cast<unsigned>(gs.texa.ta0) << std::dec
                << " aem=" << (gs.texa.aem ? 1u : 0u)
                << " ta1=0x" << std::hex << static_cast<unsigned>(gs.texa.ta1) << std::dec
                << " TEXCLUT cbw=" << static_cast<unsigned>(gs.texclut.cbw)
                << " cou=" << static_cast<unsigned>(gs.texclut.cou)
                << " cov=" << static_cast<unsigned>(gs.texclut.cov) << "\n";
            out << "Host presentation has=" << (gs.hasHostPresentationFrame ? 1u : 0u)
                << " size=" << gs.hostPresentationWidth << "x" << gs.hostPresentationHeight
                << " displayFbp=" << gs.hostPresentationDisplayFbp
                << " sourceFbp=" << gs.hostPresentationSourceFbp
                << " preferred=" << (gs.hostPresentationUsedPreferred ? 1u : 0u) << "\n\n";

            writeGsContextSection(out, "Context 0", gs.ctx[0]);
            writeGsContextSection(out, "Context 1", gs.ctx[1]);
            out << "\n";

            out << "[GS History Ring (" << history.size() << " entries, newest first)]\n";
            if (!history.empty())
            {
                out << "seq\tframe\ttick\tkind\tprim\tctx\tframebuf\tzbuf\ttest\talpha\ttex0\n";
                for (auto it = history.rbegin(); it != history.rend(); ++it)
                {
                    const GSDebugHistoryEntry &r = *it;
                    out << r.seq << '\t' << r.frameIndex << '\t' << r.vsyncTick << '\t'
                        << bcEventKindName(r.kind) << '\t' << bcPrimTypeName(r.prim.type) << '\t'
                        << (r.prim.ctxt ? 1u : 0u) << '\t'
                        << "fbp=" << r.frame.fbp << "/psm=0x" << std::hex << static_cast<unsigned>(r.frame.psm) << std::dec << '\t'
                        << "zbp=" << r.zbuf.zbp << "/m=" << (r.zbuf.zmask ? 1u : 0u) << '\t'
                        << "0x" << std::hex << r.test << '\t'
                        << "0x" << r.alpha << std::dec << '\t'
                        << "tbp=" << r.tex0.tbp0 << "/psm=0x" << std::hex << static_cast<unsigned>(r.tex0.psm) << std::dec
                        << " " << (1u << r.tex0.tw) << "x" << (1u << r.tex0.th) << "/cbp=" << r.tex0.cbp << '\n';
                }
            }
            else
            {
                std::vector<std::string> decoded;
                appendBlackBoxRecentEvents(decoded, 512u);
                out << "(live GS debug history paused for 60 FPS; decoded " << decoded.size()
                    << " recent Black Box GIF/VSync events, newest first)\n";
                for (const std::string &line : decoded)
                    out << line << '\n';
            }
            return true;
        }

        bool writeCpuIopThreadsReport(const std::filesystem::path &path,
                                      PS2Runtime &rt,
                                      TriggerKind kind,
                                      const std::string &detail,
                                      bool emergencyNoLock)
        {
            std::ofstream out(path, std::ios::out | std::ios::trunc);
            if (!out.is_open())
                return false;

            const uint8_t *rdram = rt.memory().getRDRAM();
            const R5900Context &cpu = rt.cpu();
            const EeKernelSnapshot sched = rt.eeScheduler().snapshot();

            out << "Basara2-NativePort CPU / MIPS StackWalk / Threads / IOP / Log Report\n";
            out << "trigger=" << triggerKindTag(kind) << "\n";
            out << "detail=" << detail << "\n";
            out << "executingGuest=" << (rt.eeScheduler().isExecutingGuest() ? 1 : 0)
                << " runningThreadId=" << sched.runningThreadId
                << " eeCycle=" << sched.eeCycle
                << " vsyncTick=" << rt.eeScheduler().currentVSyncTick() << "\n\n";

            out << "[Active R5900Context Snapshot]\n" << std::hex << std::setfill('0');
            out << "pc=0x" << std::setw(8) << cpu.pc
                << " hi=0x" << std::setw(16) << cpu.hi
                << " lo=0x" << std::setw(16) << cpu.lo
                << " cop0_epc=0x" << std::setw(8) << cpu.cop0_epc
                << " cop0_cause=0x" << std::setw(8) << cpu.cop0_cause
                << " cop0_status=0x" << std::setw(8) << cpu.cop0_status << "\n";
            for (int i = 0; i < 32; ++i)
            {
                const uint32_t w0 = static_cast<uint32_t>(_mm_extract_epi32(cpu.r[i], 0));
                const uint32_t w1 = static_cast<uint32_t>(_mm_extract_epi32(cpu.r[i], 1));
                out << "  r" << std::dec << std::setw(2) << std::setfill(' ') << i
                    << " = 0x" << std::hex << std::setfill('0') << std::setw(8) << w1
                    << std::setw(8) << w0;
                if ((i & 3) == 3)
                    out << "\n";
            }
            out << std::dec << std::setfill(' ') << "\n";

            const uint32_t ctxRa = static_cast<uint32_t>(_mm_extract_epi32(cpu.r[31], 0));
            const uint32_t ctxSp = static_cast<uint32_t>(_mm_extract_epi32(cpu.r[29], 0));
            const auto ctxFrames = walkMipsStack(rdram, cpu.pc, ctxRa, ctxSp, 0u);
            out << "[MIPS StackWalk (MipsStackWalk) - Active CPU Context (" << ctxFrames.size() << " frames)]\n";
            for (size_t i = 0; i < ctxFrames.size(); ++i)
            {
                const auto &f = ctxFrames[i];
                out << "  #" << i
                    << " pc=0x" << std::hex << std::setw(8) << std::setfill('0') << f.pc
                    << " entry=0x" << std::setw(8) << f.entry
                    << " sp=0x" << std::setw(8) << f.sp
                    << " ra=0x" << std::setw(8) << f.ra
                    << std::dec << std::setfill(' ') << " frameBytes=" << f.stackSize
                    << (f.guessedFromTable ? " [table]" : " [scan]") << "\n";
            }
            out << "dispatchTrace=" << ps2DispatchHistoryText() << "\n\n";

            out << "[EE Scheduler Threads (" << sched.threads.size() << " threads)]\n";
            for (const EeThreadSnapshot &th : sched.threads)
            {
                out << "  tid=" << th.id
                    << " status=" << bcThreadStatusName(th.status)
                    << " wait=" << bcWaitReasonName(th.waitReason) << "(" << th.waitId << ")"
                    << " pc=0x" << std::hex << th.pc
                    << " ra=0x" << th.ra
                    << " sp=0x" << th.sp
                    << " entry=0x" << th.entry
                    << std::dec
                    << " prio=" << th.currentPriority << "/" << th.initialPriority
                    << " wakeups=" << th.wakeupCount
                    << " inv=" << th.invocationDepth << "\n";
                if (th.status != EeThreadStatus::Dormant)
                {
                    const auto thFrames = walkMipsStack(rdram, th.pc, th.ra, th.sp, th.entry);
                    for (size_t fi = 0; fi < thFrames.size(); ++fi)
                    {
                        const auto &f = thFrames[fi];
                        out << "      frame#" << fi
                            << " pc=0x" << std::hex << f.pc
                            << " entry=0x" << f.entry
                            << " sp=0x" << f.sp
                            << " ra=0x" << f.ra
                            << std::dec << " bytes=" << f.stackSize
                            << (f.guessedFromTable ? " [table]" : " [scan]") << "\n";
                    }
                }
            }
            out << "\n";

            const ps2x::iop::DebugSnapshot iopSnap = rt.iopDebugSnapshot();
            out << "[IOP HLE Services (" << iopSnap.services.size() << ")]\n";
            for (const auto &svc : iopSnap.services)
            {
                out << "  " << svc.name << " active=" << (svc.active ? 1 : 0) << " sids=" << svc.sids.size() << "\n";
            }
            out << "\n";

            std::vector<SifRpcDebugEvent> rpcEvents;
            {
                std::unique_lock<std::mutex> rpcLock(g_rpc_mutex, std::defer_lock);
                if (!emergencyNoLock || rpcLock.try_lock())
                {
                    if (!emergencyNoLock)
                        rpcLock.lock();
                    rpcEvents.reserve(kSifRpcDebugHistoryCount);
                    for (size_t i = 0u; i < kSifRpcDebugHistoryCount; ++i)
                    {
                        if (g_sif_rpc_debug_history[i].seq != 0u)
                            rpcEvents.push_back(g_sif_rpc_debug_history[i]);
                    }
                }
            }
            std::sort(rpcEvents.begin(), rpcEvents.end(), [](const SifRpcDebugEvent &a, const SifRpcDebugEvent &b)
                      { return a.seq > b.seq; });
            out << "[RPC History (latest " << std::min<size_t>(rpcEvents.size(), 64u) << " of " << rpcEvents.size() << ")]\n";
            const size_t rpcPrintCount = std::min<size_t>(rpcEvents.size(), 64u);
            for (size_t i = 0u; i < rpcPrintCount; ++i)
            {
                const auto &e = rpcEvents[i];
                out << "  seq=" << e.seq
                    << " op=" << (e.op ? e.op : "")
                    << " tid=" << e.threadId
                    << " pc=0x" << std::hex << e.pc
                    << " sid=0x" << e.sid
                    << " rpc#=0x" << e.rpcNum
                    << " send=0x" << e.sendBuf << "/" << std::dec << e.sendSize
                    << " recv=0x" << std::hex << e.recvBuf << "/" << std::dec << e.recvSize
                    << " flags=0x" << std::hex << e.flags << std::dec
                    << " sendHex=[" << hexPreviewBytes(e.sendPreview, e.sendPreviewSize) << "]\n";
            }
            out << "\n";

            const auto logEntries = ps2_log::snapshot_runtime_log_entries();
            const size_t startIdx = (logEntries.size() > 256u) ? (logEntries.size() - 256u) : 0u;
            out << "[Runtime Log Ring Tail (" << (logEntries.size() - startIdx) << " / " << logEntries.size() << ")]\n";
            for (size_t i = startIdx; i < logEntries.size(); ++i)
            {
                out << logEntries[i].seq << '\t' << logEntries[i].text;
                if (logEntries[i].text.empty() || logEntries[i].text.back() != '\n')
                    out << '\n';
            }
            return true;
        }

        bool writeSummaryMd(const std::filesystem::path &path,
                            const std::filesystem::path &bundleDir,
                            PS2Runtime &rt,
                            TriggerKind kind,
                            const std::string &detail,
                            const GsHwTelemetrySnapshot &gsHw,
                            const RuntimePerfTelemetrySnapshot &perf,
                            uint32_t gsFrames,
                            uint64_t gsPackets,
                            const std::string &gsErr,
                            bool screenshotSaved)
        {
            std::ofstream out(path, std::ios::out | std::ios::trunc);
            if (!out.is_open())
                return false;

            const uint64_t vt = std::max(
                rt.eeScheduler().currentVSyncTick(),
                rt.memory().gs().vsyncTick.load(std::memory_order_acquire));
            const std::string capPath = (bundleDir / "capture.gs").generic_string();

            out << "# Basara2 Bug Bundle Summary\n\n";
            out << "- **Bundle**: `" << bundleDir.generic_string() << "`\n";
            out << "- **Trigger**: `" << triggerKindTag(kind) << "`\n";
            out << "- **Detail**: " << detail << "\n";
            out << "- **VSync Tick**: `" << vt << "`\n";
            out << "- **FPS / Frame ms**: `" << std::fixed << std::setprecision(1) << perf.fps
                << " FPS` (guest `" << perf.guestFps << " FPS`, last `" << perf.lastFrameMs
                << " ms`, worst `" << perf.worstFrameMs << " ms`)\n"
                << std::defaultfloat;
            out << "- **GS Counters**: `skippedPrim=" << gsHw.skippedPrim
                << "`, `skippedPsm=" << gsHw.skippedPsm
                << "`, `unsupportedBlend=" << gsHw.unsupportedBlend
                << "`, `softBlend=" << gsHw.softBlendBatches
                << "`, `ringStalls=" << gsHw.ringStalls
                << "`, `oversized=" << gsHw.oversizedBatches
                << "`, `shaderErrors=" << gsHw.shaderErrors << "`\n";
            out << "- **Audio Underrun Frames Total**: `" << perf.audioUnderrunTotal << "`\n\n";

            out << "## Settings (`basara2.ini`)\n";
            out << "| Key | Value |\n|---|---|\n";
            out << "| aspectMode | `" << basara::settings::aspectMode() << "` |\n";
            out << "| trueWidescreen3d | `" << (basara::settings::trueWidescreen3d() ? 1 : 0) << "` |\n";
            out << "| keepHud43 | `" << (basara::settings::keepHud43() ? 1 : 0) << "` |\n";
            out << "| upscale | `" << basara::settings::upscale() << "x` |\n";
            out << "| halfPixelBloom | `" << (basara::settings::halfPixelBloom() ? 1 : 0) << "` |\n";
            out << "| casSharpen | `" << basara::settings::casSharpen() << "` |\n";
            out << "| vsync | `" << (basara::settings::vsync() ? 1 : 0) << "` |\n";
            out << "| autoBugCapture | `" << (basara::settings::autoBugCapture() ? 1 : 0) << "` |\n\n";

            out << "## Bundle Files\n";
            out << "- `screenshot.png`: " << (screenshotSaved ? "captured" : "pending / unavailable (crash/no window)") << "\n";
            out << "- `capture.gs`: " << (gsErr.empty() ? (std::to_string(gsFrames) + " frame(s), " + std::to_string(gsPackets) + " packets") : ("error: " + gsErr)) << "\n";
            out << "- `gs_report.txt`: written\n";
            out << "- `cpu_iop_threads.txt`: written\n";
            out << "- `summary.md`: written\n\n";

            out << "## Replay Command\n";
            out << "```bat\n";
            out << "03_BUILD\\PS2Recomp\\ps2xRuntime\\RelWithDebInfo\\ps2EntryRunner.exe --gs-replay \"" << capPath << "\"\n";
            out << "03_BUILD\\PS2Recomp\\ps2xRuntime\\RelWithDebInfo\\ps2EntryRunner.exe --gs-replay \"" << capPath << "\" --gs-step\n";
            out << "```\n";
            return true;
        }

        bool writeFullBundleToDir(PS2Runtime &rt,
                                  const std::filesystem::path &bundleDir,
                                  TriggerKind kind,
                                  const std::string &detail,
                                  bool screenshotAlreadySaved,
                                  bool emergencyNoLock,
                                  std::string &outSummaryMsg)
        {
            std::error_code ec;
            std::filesystem::create_directories(bundleDir, ec);

            GsHwTelemetrySnapshot gsHw{};
            RuntimePerfTelemetrySnapshot perf{};
            {
                auto &c = coord();
                std::unique_lock<std::mutex> lock(c.mutex, std::defer_lock);
                if (!emergencyNoLock || lock.try_lock())
                {
                    if (!emergencyNoLock)
                        lock.lock();
                    gsHw = c.gsHw;
                    perf = c.perf;
                }
            }
            perf.audioUnderrunTotal = g_audioUnderrunFramesTotal.load(std::memory_order_relaxed);

            uint32_t gsFrames = 0u;
            uint64_t gsPackets = 0u;
            std::string gsErr;
            const std::filesystem::path gsPath = bundleDir / "capture.gs";
            if (std::filesystem::exists(gsPath, ec) && !ec && std::filesystem::file_size(gsPath, ec) > 64u)
            {
                const auto capSt = ps2x::gs_dump::getCaptureStatus();
                gsFrames = static_cast<uint32_t>(std::max(1, capSt.totalFrames));
                gsPackets = capSt.packetsWritten;
            }
            else
            {
                flushBlackBoxToGsFile(gsPath, gsFrames, gsPackets, gsErr, emergencyNoLock);
            }

            writeGsFullReport(bundleDir / "gs_report.txt", rt, kind, detail, gsHw, gsFrames, gsPackets, gsErr, emergencyNoLock);
            writeCpuIopThreadsReport(bundleDir / "cpu_iop_threads.txt", rt, kind, detail, emergencyNoLock);
            writeSummaryMd(bundleDir / "summary.md",
                           bundleDir,
                           rt,
                           kind,
                           detail,
                           gsHw,
                           perf,
                           gsFrames,
                           gsPackets,
                           gsErr,
                           screenshotAlreadySaved);

            outSummaryMsg = bundleDir.generic_string();
            return true;
        }
    }

    void registerActiveRuntime(PS2Runtime *rt)
    {
        coord().activeRuntime.store(rt, std::memory_order_release);
    }

    void requestManualCapture()
    {
        g_manualCaptureRequested.store(true, std::memory_order_release);
    }

    bool consumeManualCaptureRequest()
    {
        return g_manualCaptureRequested.exchange(false, std::memory_order_acq_rel);
    }

    void updateGsHwTelemetry(const GsHwTelemetrySnapshot &snap)
    {
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        c.gsHw = snap;
    }

    GsHwTelemetrySnapshot getGsHwTelemetry()
    {
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        return c.gsHw;
    }

    void reportGsAnomaly(TriggerKind kind, uint64_t dedupKey, const std::string &detail)
    {
        if (!basara::settings::autoBugCapture())
            return;
        if (ps2x::gs_dump::g_replayActive.load(std::memory_order_acquire))
            return;
        // Defer bundle serialization off the GS HW worker thread to prevent AB-BA lock inversion
        // with GS::m_stateMutex (EE thread holds m_stateMutex while waiting on GS backend).
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        if (c.pendingAsyncAnomalies.size() < 16u)
        {
            c.pendingAsyncAnomalies.push_back({kind, dedupKey, detail});
        }
    }

    void updatePerfStats(double fps, double guestFps, double lastFrameMs, double worstFrameMs, uint32_t consecutiveSlowFrames)
    {
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        c.perf.fps = fps;
        c.perf.guestFps = guestFps;
        c.perf.lastFrameMs = lastFrameMs;
        c.perf.worstFrameMs = worstFrameMs;
        c.perf.consecutiveSlowFrames = consecutiveSlowFrames;
        c.perf.audioUnderrunTotal = g_audioUnderrunFramesTotal.load(std::memory_order_relaxed);
    }

    RuntimePerfTelemetrySnapshot getPerfStats()
    {
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        RuntimePerfTelemetrySnapshot p = c.perf;
        p.audioUnderrunTotal = g_audioUnderrunFramesTotal.load(std::memory_order_relaxed);
        return p;
    }

    void reportAudioUnderrunBurst(uint64_t deltaFrames, uint64_t totalFrames)
    {
        if (!basara::settings::autoBugCapture())
            return;
        if (ps2x::gs_dump::g_replayActive.load(std::memory_order_acquire))
            return;
        // Defer bundle serialization off the real-time WASAPI audio thread.
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        if (c.pendingAsyncAnomalies.size() < 16u)
        {
            c.pendingAsyncAnomalies.push_back(
                {TriggerKind::AudioUnderrun,
                 totalFrames / 4800u,
                 "WASAPI audio underrun burst +" + std::to_string(deltaFrames) +
                     " frames (total=" + std::to_string(totalFrames) + ")"});
        }
    }

    static void drainPendingAsyncAnomalies()
    {
        std::vector<BugCatcherCoordinator::PendingAsyncAnomaly> batch;
        {
            auto &c = coord();
            std::lock_guard<std::mutex> lock(c.mutex);
            if (c.pendingAsyncAnomalies.empty())
                return;
            batch.swap(c.pendingAsyncAnomalies);
        }
        for (const auto &item : batch)
        {
            reportAutoAnomaly(item.kind, item.dedupKey, item.detail);
        }
    }

    std::filesystem::path prepareManualBundleDir()
    {
        return makeUniqueBundleDir("bug_manual");
    }

    bool finalizeManualBundle(PS2Runtime &rt,
                              const std::filesystem::path &bundleDir,
                              bool screenshotSaved,
                              std::string &outError)
    {
        outError.clear();
        std::string savedPath;
        writeFullBundleToDir(rt,
                             bundleDir,
                             TriggerKind::Manual,
                             "Manual trigger (F9 / UI button)",
                             screenshotSaved,
                             false,
                             savedPath);
        {
            auto &c = coord();
            std::lock_guard<std::mutex> lock(c.mutex);
            ++c.manualCount;
            c.lastBundlePath = savedPath;
            c.lastReason = "manual";
            c.lastError.clear();
        }
        const std::string toast = (basara::settings::uiIndonesian() ? "Laporan bug tersimpan: " : "Bug saved: ") + savedPath;
        setToast(toast, 3.0);
        std::fprintf(stderr, "[bug-catcher] %s\n", toast.c_str());
        return true;
    }

    void reportAutoAnomaly(TriggerKind kind, uint64_t dedupKey, const std::string &detail)
    {
        static thread_local bool t_inReport = false;
        if (t_inReport)
            return;
        if (!basara::settings::autoBugCapture())
            return;
        if (ps2x::gs_dump::g_replayActive.load(std::memory_order_acquire))
            return;

        PS2Runtime *rt = coord().activeRuntime.load(std::memory_order_acquire);
        if (!rt)
            return;

        const size_t idx = static_cast<size_t>(kind);
        if (idx >= static_cast<size_t>(TriggerKind::Count))
            return;

        std::filesystem::path bundleDir;
        {
            auto &c = coord();
            std::lock_guard<std::mutex> lock(c.mutex);
            if (c.autoCount >= kMaxAutoBundlesPerSession)
                return;
            const auto now = std::chrono::steady_clock::now();
            if (now - c.lastTrigger[idx] < std::chrono::seconds(kCooldownSeconds))
                return;
            const uint64_t fullKey = (static_cast<uint64_t>(idx) << 48) ^ dedupKey;
            if (!c.dedupSeen.insert(fullKey).second)
                return;

            c.lastTrigger[idx] = now;
            ++c.autoCount;
            bundleDir = makeUniqueBundleDir(std::string("bug_auto_") + triggerKindTag(kind));
            c.lastBundlePath = bundleDir.generic_string();
            c.lastReason = triggerKindTag(kind);
        }

        t_inReport = true;
        std::string savedPath;
        const bool emergencyNoLock = (kind == TriggerKind::HangWatchdog || kind == TriggerKind::Crash);
        writeFullBundleToDir(*rt, bundleDir, kind, detail, false, emergencyNoLock, savedPath);
        {
            auto &c = coord();
            std::lock_guard<std::mutex> lock(c.mutex);
            c.hasPendingAutoScreenshot = true;
            c.pendingAutoPngPath = bundleDir / "screenshot.png";
            c.pendingAutoToastText = "Auto bug (" + std::string(triggerKindTag(kind)) + "): " + savedPath;
        }
        std::fprintf(stderr, "[bug-catcher] Auto bug saved (%s): %s | %s\n",
                     triggerKindTag(kind), savedPath.c_str(), detail.c_str());
        t_inReport = false;
    }

    bool consumePendingAutoScreenshotPath(std::filesystem::path &outPngPath, std::string &outToastText)
    {
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        if (!c.hasPendingAutoScreenshot)
            return false;
        c.hasPendingAutoScreenshot = false;
        outPngPath = c.pendingAutoPngPath;
        outToastText = c.pendingAutoToastText;
        return true;
    }

    void flushEmergencyCrashBundle(const char *reason, const std::string &detail)
    {
        if (!basara::settings::autoBugCapture())
            return;
        PS2Runtime *rt = coord().activeRuntime.load(std::memory_order_acquire);
        if (!rt)
            return;

        static std::atomic<bool> s_crashFlushed{false};
        if (s_crashFlushed.exchange(true, std::memory_order_acq_rel))
            return;

        const std::filesystem::path dir = makeUniqueBundleDir("bug_auto_crash");
        std::string savedPath;
        writeFullBundleToDir(*rt,
                             dir,
                             TriggerKind::Crash,
                             std::string(reason ? reason : "crash") + ": " + detail,
                             false,
                             true,
                             savedPath);
        std::fprintf(stderr, "[bug-catcher] Emergency crash bundle written -> %s\n", savedPath.c_str());
    }

    void setToast(const std::string &msg, double durationSec)
    {
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        c.toastText = msg;
        c.toastUntil = std::chrono::steady_clock::now() +
                       std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                           std::chrono::duration<double>(std::max(0.5, durationSec)));
    }

    bool getActiveToast(std::string &outMsg)
    {
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        if (c.toastText.empty() || std::chrono::steady_clock::now() >= c.toastUntil)
            return false;
        outMsg = c.toastText;
        return true;
    }

    BugCatcherStatus getStatus()
    {
        auto &c = coord();
        std::lock_guard<std::mutex> lock(c.mutex);
        BugCatcherStatus st{};
        st.autoEnabled = basara::settings::autoBugCapture();
        st.manualCount = c.manualCount;
        st.autoCount = c.autoCount;
        st.autoLimit = kMaxAutoBundlesPerSession;
        st.lastBundlePath = c.lastBundlePath;
        st.lastReason = c.lastReason;
        st.lastError = c.lastError;
        return st;
    }
}

namespace
{
    Shader s_hostScaleShader{};
    bool s_hostScaleShaderInit = false;
    int s_locHostSrcSize = -1;
    int s_locHostDstSize = -1;
    int s_locHostFilter = -1;

    void ensureHostScaleShader()
    {
        if (s_hostScaleShaderInit)
            return;
        s_hostScaleShaderInit = true;
        static const char *kHostScaleFs = R"(#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
out vec4 finalColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec2 uSrcSize;
uniform vec2 uDstSize;
uniform int uFilterMode;

float luma3(vec3 c)
{
    return dot(c, vec3(0.299, 0.587, 0.114));
}

float lanczos2(float x)
{
    x = abs(x);
    if (x >= 2.0) return 0.0;
    if (x < 1e-4) return 1.0;
    float px = 3.14159265 * x;
    return (sin(px) / px) * (sin(px * 0.5) / (px * 0.5));
}

vec4 sampleLanczos2Up(vec2 pos, ivec2 sz)
{
    ivec2 lo = ivec2(0);
    ivec2 hi = max(sz - ivec2(1), ivec2(0));
    vec2 fcoord = pos - 0.5;
    ivec2 base = ivec2(floor(fcoord));
    vec2 f = fcoord - vec2(base);
    vec4 acc = vec4(0.0);
    float wSum = 0.0;
    vec4 cMin = vec4(1e9);
    vec4 cMax = vec4(-1e9);
    for (int j = -1; j <= 2; ++j)
    {
        float wy = lanczos2(float(j) - f.y);
        for (int i = -1; i <= 2; ++i)
        {
            float wx = lanczos2(float(i) - f.x);
            float w = wx * wy;
            vec4 s = texelFetch(texture0, clamp(base + ivec2(i, j), lo, hi), 0);
            acc += s * w;
            wSum += w;
            if (i >= 0 && i <= 1 && j >= 0 && j <= 1)
            {
                cMin = min(cMin, s);
                cMax = max(cMax, s);
            }
        }
    }
    vec4 res = acc / max(wSum, 1e-5);
    return vec4(clamp(res.rgb, cMin.rgb, cMax.rgb), clamp(res.a, 0.0, 1.0));
}

vec4 sampleFsr1Up(vec2 pos, ivec2 sz)
{
    ivec2 lo = ivec2(0);
    ivec2 hi = max(sz - ivec2(1), ivec2(0));
    vec2 fcoord = pos - 0.5;
    ivec2 base = ivec2(floor(fcoord));
    vec2 pp = fcoord - vec2(base);

    vec4 b = texelFetch(texture0, clamp(base + ivec2(0, -1), lo, hi), 0);
    vec4 c = texelFetch(texture0, clamp(base + ivec2(1, -1), lo, hi), 0);
    vec4 e = texelFetch(texture0, clamp(base + ivec2(-1, 0), lo, hi), 0);
    vec4 f = texelFetch(texture0, clamp(base + ivec2(0, 0), lo, hi), 0);
    vec4 g = texelFetch(texture0, clamp(base + ivec2(1, 0), lo, hi), 0);
    vec4 h = texelFetch(texture0, clamp(base + ivec2(2, 0), lo, hi), 0);
    vec4 i = texelFetch(texture0, clamp(base + ivec2(-1, 1), lo, hi), 0);
    vec4 j = texelFetch(texture0, clamp(base + ivec2(0, 1), lo, hi), 0);
    vec4 k = texelFetch(texture0, clamp(base + ivec2(1, 1), lo, hi), 0);
    vec4 l = texelFetch(texture0, clamp(base + ivec2(2, 1), lo, hi), 0);
    vec4 n = texelFetch(texture0, clamp(base + ivec2(0, 2), lo, hi), 0);
    vec4 o = texelFetch(texture0, clamp(base + ivec2(1, 2), lo, hi), 0);

    float lf = luma3(f.rgb), lg = luma3(g.rgb), lj = luma3(j.rgb), lk = luma3(k.rgb);
    float lb = luma3(b.rgb), lc = luma3(c.rgb), le = luma3(e.rgb), lh = luma3(h.rgb);
    float li = luma3(i.rgb), ll = luma3(l.rgb), ln = luma3(n.rgb), loL = luma3(o.rgb);

    vec2 grad = vec2(
        (1.0 - pp.x) * (1.0 - pp.y) * (lg - le) + pp.x * (1.0 - pp.y) * (lh - lf) +
        (1.0 - pp.x) * pp.y * (lk - li) + pp.x * pp.y * (ll - lj),
        (1.0 - pp.x) * (1.0 - pp.y) * (lj - lb) + pp.x * (1.0 - pp.y) * (lk - lc) +
        (1.0 - pp.x) * pp.y * (ln - lf) + pp.x * pp.y * (loL - lg));
    float gradLen = length(grad);
    vec2 dir = (gradLen > 1e-4) ? (grad / gradLen) : vec2(1.0, 0.0);
    float aniso = clamp(gradLen * 3.0, 0.0, 1.0);
    vec2 stretch = vec2(1.0 + aniso * 0.45, 1.0 - aniso * 0.25);

    vec4 acc = vec4(0.0);
    float wSum = 0.0;
    ivec2 offs[12] = ivec2[12](
        ivec2(0,-1), ivec2(1,-1), ivec2(-1,0), ivec2(0,0), ivec2(1,0), ivec2(2,0),
        ivec2(-1,1), ivec2(0,1), ivec2(1,1), ivec2(2,1), ivec2(0,2), ivec2(1,2));
    vec4 taps[12] = vec4[12](b, c, e, f, g, h, i, j, k, l, n, o);
    for (int t = 0; t < 12; ++t)
    {
        vec2 d = vec2(offs[t]) - pp;
        vec2 rot = vec2(d.x * dir.x + d.y * dir.y, -d.x * dir.y + d.y * dir.x) * stretch;
        float dist2 = dot(rot, rot);
        float w = (dist2 >= 4.0) ? 0.0 : lanczos2(sqrt(dist2));
        acc += taps[t] * w;
        wSum += w;
    }
    vec4 cMin = min(min(f, g), min(j, k));
    vec4 cMax = max(max(f, g), max(j, k));
    vec4 easu = vec4(clamp((acc / max(wSum, 1e-5)).rgb, cMin.rgb, cMax.rgb), clamp((acc / max(wSum, 1e-5)).a, 0.0, 1.0));
    vec3 cardAvg = 0.25 * (b.rgb + e.rgb + g.rgb + j.rgb);
    vec3 rcas = clamp(easu.rgb + 0.12 * (easu.rgb - cardAvg), cMin.rgb, cMax.rgb);
    return vec4(rcas, easu.a);
}

vec4 sampleSsaaDown(vec2 uv, vec2 ratio, vec2 invSrc)
{
    vec2 stepUv = ratio * 0.45 * invSrc;
    vec4 acc = vec4(0.0);
    float wSum = 0.0;
    for (int j = -1; j <= 2; ++j)
    {
        float fy = (float(j) - 0.5) * 0.9;
        float wy = lanczos2(fy);
        for (int i = -1; i <= 2; ++i)
        {
            float fx = (float(i) - 0.5) * 0.9;
            float w = lanczos2(fx) * wy;
            vec2 suv = clamp(uv + vec2(float(i) - 0.5, float(j) - 0.5) * stepUv, invSrc * 0.5, vec2(1.0) - invSrc * 0.5);
            acc += texture(texture0, suv) * w;
            wSum += w;
        }
    }
    return clamp(acc / max(wSum, 1e-5), 0.0, 1.0);
}

void main()
{
    ivec2 sz = max(textureSize(texture0, 0), ivec2(1));
    vec2 ratio = max(uSrcSize / max(uDstSize, vec2(1.0)), vec2(0.01));
    vec2 pos = fragTexCoord * vec2(sz);
    vec4 col;
    if (ratio.x > 1.05 || ratio.y > 1.05)
        col = sampleSsaaDown(fragTexCoord, ratio, 1.0 / vec2(sz));
    else if (uFilterMode == 2)
        col = sampleFsr1Up(pos, sz);
    else if (uFilterMode == 1)
        col = sampleLanczos2Up(pos, sz);
    else
        col = texture(texture0, fragTexCoord);
    finalColor = col * colDiffuse * fragColor;
}
)";
        s_hostScaleShader = LoadShaderFromMemory(nullptr, kHostScaleFs);
        if (s_hostScaleShader.id != 0)
        {
            s_locHostSrcSize = GetShaderLocation(s_hostScaleShader, "uSrcSize");
            s_locHostDstSize = GetShaderLocation(s_hostScaleShader, "uDstSize");
            s_locHostFilter = GetShaderLocation(s_hostScaleShader, "uFilterMode");
        }
    }

    void shutdownHostScaleShader()
    {
        if (s_hostScaleShaderInit && s_hostScaleShader.id != 0)
        {
            UnloadShader(s_hostScaleShader);
            s_hostScaleShader = {};
        }
        s_hostScaleShaderInit = false;
    }

    void presentHostWindowFrame(PS2Runtime *rt,
                                Texture2D &frameTex,
                                uint32_t presentWidth,
                                uint32_t presentHeight,
                                uint64_t vt,
                                const std::function<void()> &drawOverlay)
    {
#if !defined(PLATFORM_VITA) && !defined(__ANDROID__)
        if (IsKeyPressed(KEY_F2))
        {
            basara::settings::setAspectMode((basara::settings::aspectMode() + 1) % 4);
        }
        if (IsKeyPressed(KEY_F9))
        {
            ps2x::bug_catcher::requestManualCapture();
        }
        basara::settings::setFastForwardHeld(!basara::settings::uiOverlayVisible() && IsKeyDown(KEY_TAB));
        static bool s_appliedVsync = basara::settings::vsync();
        const bool wantVsync = basara::settings::vsync();
        if (wantVsync != s_appliedVsync)
        {
            s_appliedVsync = wantVsync;
            if (wantVsync)
            {
                SetWindowState(FLAG_VSYNC_HINT);
            }
            else
            {
                ClearWindowState(FLAG_VSYNC_HINT);
            }
        }
        static bool s_exclusiveFullscreen = []()
        {
            const char *env = std::getenv("BASARA_EXCLUSIVE_FULLSCREEN");
            return env && *env && env[0] != '0';
        }();
        static int s_savedWinW = HOST_WINDOW_WIDTH;
        static int s_savedWinH = HOST_WINDOW_HEIGHT;
        const bool altHeld = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT);
        if (IsKeyPressed(KEY_F11) || (altHeld && IsKeyPressed(KEY_ENTER)) ||
            basara::settings::consumeFullscreenToggleRequest())
        {
            if (s_exclusiveFullscreen)
            {
                if (IsWindowFullscreen())
                {
                    ToggleFullscreen();
                    SetWindowSize(s_savedWinW, s_savedWinH);
                }
                else
                {
                    s_savedWinW = std::max(GetScreenWidth(), HOST_WINDOW_WIDTH);
                    s_savedWinH = std::max(GetScreenHeight(), HOST_WINDOW_HEIGHT);
                    const int monitor = GetCurrentMonitor();
                    SetWindowSize(GetMonitorWidth(monitor), GetMonitorHeight(monitor));
                    if (void *glfwWin = glfwGetCurrentContext())
                    {
                        glfwSetWindowAttrib(glfwWin, 0x00020006 /* GLFW_AUTO_ICONIFY */, 0 /* GLFW_FALSE */);
                    }
                    ToggleFullscreen();
                }
            }
            else
            {
                if (IsWindowFullscreen())
                {
                    ToggleFullscreen();
                }
                ToggleBorderlessWindowed();
            }
            basara::settings::setFullscreen(IsWindowFullscreen() || IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE));
        }
#endif

        static bool s_pendingManualGs = false;
        static std::filesystem::path s_pendingManualDir;
        static std::chrono::steady_clock::time_point s_pendingManualDeadline{};
        static const bool s_blackBoxForcedByEnv = []()
        {
            if (const char *envBb = std::getenv("BASARA_BLACKBOX"); envBb && *envBb)
            {
                return envBb[0] != '0';
            }
            const char *mAfter = std::getenv("BASARA_TEST_BUG_MANUAL_AFTER");
            const char *aAfter = std::getenv("BASARA_TEST_BUG_AUTO_AFTER");
            return (mAfter && *mAfter && std::strtoull(mAfter, nullptr, 10) > 0u) ||
                   (aAfter && *aAfter && std::strtoull(aAfter, nullptr, 10) > 0u);
        }();
        const bool manualReqNow = (rt != nullptr) && ps2x::bug_catcher::consumeManualCaptureRequest();
        bool manualCaptureNow = false;
        std::filesystem::path readyManualDir;
        if (manualReqNow && !s_pendingManualGs)
        {
            const bool needOnDemandGs = !basara::settings::autoBugCapture() &&
                                        !s_blackBoxForcedByEnv &&
                                        !ps2x::gs_dump::g_replayActive.load(std::memory_order_acquire) &&
                                        !ps2x::gs_dump::g_captureArmedOrActive.load(std::memory_order_acquire) &&
                                        !basara::settings::isGamePaused();
            if (needOnDemandGs)
            {
                s_pendingManualDir = ps2x::bug_catcher::prepareManualBundleDir();
                ps2x::gs_dump::requestCapture(s_pendingManualDir / "capture.gs", 3, 0u);
                s_pendingManualDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
                s_pendingManualGs = true;
            }
            else
            {
                manualCaptureNow = true;
            }
        }
        if (s_pendingManualGs && rt != nullptr)
        {
            const auto capSt = ps2x::gs_dump::getCaptureStatus();
            if ((!capSt.pending && !capSt.active) || std::chrono::steady_clock::now() >= s_pendingManualDeadline)
            {
                if (capSt.pending || capSt.active)
                {
                    ps2x::gs_dump::stopCapture();
                }
                s_pendingManualGs = false;
                readyManualDir = std::move(s_pendingManualDir);
                manualCaptureNow = true;
            }
        }
        std::filesystem::path pendingAutoPng;
        std::string pendingAutoToast;
        const bool autoShotNow = ps2x::bug_catcher::consumePendingAutoScreenshotPath(pendingAutoPng, pendingAutoToast);
        bool pineSnapNow = false;
        std::filesystem::path pineSnapPath;
#if !defined(PLATFORM_VITA)
        static const bool s_pineSnapEnabled = []()
        {
            if (const char *env = std::getenv("BASARA_PINE"); env && *env && env[0] != '0')
                return true;
            return false;
        }();
        if (s_pineSnapEnabled && rt != nullptr)
        {
            if (uint8_t *rd = rt->memory().getRDRAM())
            {
                uint32_t snapCmd = 0u;
                std::memcpy(&snapCmd, rd + 0x0007FF88u, 4u);
                const uint16_t snapTag = static_cast<uint16_t>(snapCmd & 0xFFFFu);
                if ((snapCmd & 0xFFFF0000u) == 0xB2520000u && snapTag != 0u && snapTag < 0xFFFEu)
                {
                    char pathBuf[112]{};
                    std::memcpy(pathBuf, rd + 0x0007FF90u, sizeof(pathBuf) - 1u);
                    if (pathBuf[0] != '\0')
                    {
                        pineSnapPath = std::filesystem::path(pathBuf);
                        pineSnapNow = true;
                    }
                    else
                    {
                        const uint32_t failAck = 0xB252FFFEu;
                        std::memcpy(rd + 0x0007FF88u, &failAck, 4u);
                    }
                }
            }
        }
#endif
        const bool suppressToastThisFrame = manualCaptureNow || autoShotNow || pineSnapNow;

        BeginDrawing();
        ClearBackground(BLACK);
        const float srcWidth = static_cast<float>(std::max<uint32_t>(1u, presentWidth));
        const float srcHeight = static_cast<float>(std::max<uint32_t>(1u, presentHeight));
        const float screenWidth = static_cast<float>(GetScreenWidth());
        const float screenHeight = static_cast<float>(GetScreenHeight());
        // PS2 NTSC interlaced fields (512x224 or upscaled 1024x448) represent a 4:3 frame by default.
        const bool isHalfHeightField = (presentHeight <= 256u) || (srcWidth / srcHeight > 1.85f);
        const float displayHeight = (presentHeight <= 256u) ? (srcHeight * 2.0f) : srcHeight;
        float displayWidth = isHalfHeightField ? (displayHeight * (4.0f / 3.0f)) : srcWidth;
#if !defined(PLATFORM_VITA) && !defined(__ANDROID__)
        const int curAspectMode = basara::settings::aspectMode();
        const bool moviePlaying = basara::subtitles::isMoviePlaying();
        const bool keep43Fmv = moviePlaying && basara::settings::fmvBlurSidebars() && (curAspectMode == 1 || curAspectMode == 2 || curAspectMode == 3);
        if (keep43Fmv)
            displayWidth = displayHeight * (4.0f / 3.0f);
        else if (curAspectMode == 1)
            displayWidth = displayHeight * (16.0f / 9.0f);
        else if (curAspectMode == 3)
            displayWidth = displayHeight * (21.0f / 9.0f);
        else if (curAspectMode == 2 && screenHeight > 0.0f)
            displayWidth = displayHeight * (screenWidth / screenHeight);
#endif
        const float scale = std::min(screenWidth / displayWidth, screenHeight / displayHeight);
        const float dstWidth = displayWidth * scale;
        const float dstHeight = displayHeight * scale;
        const Rectangle srcRect{0.0f, 0.0f, srcWidth, srcHeight};
        const Rectangle dstRect{
            (screenWidth - dstWidth) * 0.5f,
            (screenHeight - dstHeight) * 0.5f,
            dstWidth,
            dstHeight};
#if !defined(PLATFORM_VITA) && !defined(__ANDROID__)
        if (keep43Fmv && dstWidth + 4.0f < screenWidth)
        {
            const float coverScale = std::max(screenWidth / displayWidth, screenHeight / displayHeight) * 1.06f;
            const float bgW = displayWidth * coverScale;
            const float bgH = displayHeight * coverScale;
            const float bgX = (screenWidth - bgW) * 0.5f;
            const float bgY = (screenHeight - bgH) * 0.5f;
            const Color sidebarTint{150, 155, 175, 58};
            const float offsets[5][2] = {{0.0f, 0.0f}, {-14.0f, -8.0f}, {14.0f, -8.0f}, {-14.0f, 8.0f}, {14.0f, 8.0f}};
            for (const auto &off : offsets)
            {
                DrawTexturePro(frameTex, srcRect, Rectangle{bgX + off[0], bgY + off[1], bgW, bgH},
                               Vector2{0.0f, 0.0f}, 0.0f, sidebarTint);
            }
            DrawRectangle(0, 0, static_cast<int>(screenWidth), static_cast<int>(screenHeight), Color{6, 8, 14, 125});
        }
#endif
        const int presentFilterMode = basara::settings::presentFilter();
        const bool needHostDownscale = (srcWidth > dstWidth * 1.05f) || (srcHeight > dstHeight * 1.05f);
        bool usedHostScaleShader = false;
        if (presentFilterMode != 0 || needHostDownscale)
        {
            ensureHostScaleShader();
            if (s_hostScaleShader.id != 0)
            {
                const float srcVec[2] = {srcWidth, srcHeight};
                const float dstVec[2] = {dstWidth, dstHeight};
                SetShaderValue(s_hostScaleShader, s_locHostSrcSize, srcVec, SHADER_UNIFORM_VEC2);
                SetShaderValue(s_hostScaleShader, s_locHostDstSize, dstVec, SHADER_UNIFORM_VEC2);
                SetShaderValue(s_hostScaleShader, s_locHostFilter, &presentFilterMode, SHADER_UNIFORM_INT);
                BeginShaderMode(s_hostScaleShader);
                usedHostScaleShader = true;
            }
        }
        DrawTexturePro(frameTex, srcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        if (usedHostScaleShader)
        {
            EndShaderMode();
        }
#if !defined(PLATFORM_VITA) && !defined(__ANDROID__)
        basara::text_overlay::renderQueuedFrame(dstRect, basara::settings::isHud43Active());
        ps2PumpHostMouseFrame();
        if (rt != nullptr && !basara::settings::isGamePaused())
        {
            uint8_t *rd = rt->memory().getRDRAM();
            basara::subtitles::pollBattleIntro(rd);
            const auto sb = basara::sandbox::tickAndRead(rd, PS2_RAM_SIZE);
            uint16_t liveStageId = 0u;
            if (sb.inBattle && rd)
            {
                std::memcpy(&liveStageId, rd + 0x0051C1ACu, 2u);
            }
            basara::settings::setLiveBattleStage(sb.inBattle, liveStageId);
            if (basara::sandbox::showHud() && sb.inBattle && !suppressToastThisFrame && !basara::settings::uiOverlayVisible())
            {
                char hudBuf[128];
                std::snprintf(hudBuf, sizeof(hudBuf), "HP %d/%d  |  BASARA %d/%d  |  DRIVE %u/3",
                              sb.hp, sb.maxHp, sb.basara, sb.maxBasara, static_cast<unsigned>(sb.driveOrbs));
                const int fs = 16;
                const int tw = MeasureText(hudBuf, fs);
                const int hx = static_cast<int>(dstRect.x + 16.0f);
                const int hy = static_cast<int>(dstRect.y + 16.0f);
                DrawRectangleRounded(Rectangle{static_cast<float>(hx - 8), static_cast<float>(hy - 5),
                                               static_cast<float>(tw + 16), static_cast<float>(fs + 10)},
                                     0.25f, 6, Color{10, 12, 18, 195});
                DrawText(hudBuf, hx, hy, fs, Color{238, 198, 111, 255});
            }
            if (basara::settings::discordRpc())
            {
                const bool idUi = basara::settings::uiIndonesian();
                if (sb.inBattle)
                {
                    uint16_t rawSt = 0u, rawCh = 0u;
                    if (rd)
                    {
                        std::memcpy(&rawSt, rd + 0x0051C1ACu, 2u);
                        std::memcpy(&rawCh, rd + 0x0051C1C4u, 2u);
                    }
                    const std::string det = basara::subtitles::charName(rawCh) + (idUi ? " - Sedang Bertempur" : " - In Battle");
                    const std::string stt = basara::subtitles::stageTitle(rawSt, idUi);
                    basara::discord_rpc::tick(det.c_str(), stt.c_str(), true, true);
                }
                else
                {
                    basara::discord_rpc::tick(idUi ? "Menu Utama / Persiapan" : "Main Menu / Camp",
                                              "Sengoku Basara 2: Heroes", true, false);
                }
            }
            else
            {
                basara::discord_rpc::tick("", "", false, false);
            }
        }
        if (!manualCaptureNow && !autoShotNow && !basara::settings::uiOverlayVisible())
        {
            const auto sub = basara::subtitles::currentActive();
            if (sub.valid)
            {
                basara::text_overlay::drawWrappedSubtitleBox(dstRect, sub.speaker, sub.text);
            }
        }
#endif

        if (drawOverlay)
        {
            drawOverlay();
        }
#if !defined(PLATFORM_VITA)
        if (!suppressToastThisFrame)
        {
            if (!ps2x::gs_dump::g_replayActive.load(std::memory_order_acquire) &&
                !basara::settings::uiOverlayVisible() &&
                (basara::settings::textLanguage() != 0 || basara::settings::subtitleLang() != 0))
            {
                static bool s_bootCreditStarted = false;
                static std::chrono::steady_clock::time_point s_bootCreditT0;
                if (!s_bootCreditStarted)
                {
                    s_bootCreditStarted = true;
                    s_bootCreditT0 = std::chrono::steady_clock::now();
                }
                const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - s_bootCreditT0).count();
                if (elapsed >= 0.0f && elapsed < 4.8f)
                {
                    float alpha = 1.0f;
                    if (elapsed < 0.35f)
                        alpha = elapsed / 0.35f;
                    else if (elapsed > 3.6f)
                        alpha = (4.8f - elapsed) / 1.2f;
                    alpha = std::clamp(alpha, 0.0f, 1.0f);

                    const char *creditTxt = basara::settings::uiIndonesian()
                                                ? "Translated by krixsan  \xC2\xB7  Proyek Fan Gratis (Dilarang Dijual)"
                                                : "Translated by krixsan  \xC2\xB7  Free Fan Project (Not for Sale)";
                    const Font uiFnt = basara::text_overlay::getUiFontHost();
                    const float fsz = 17.0f;
                    const float sp = 0.4f;
                    const float tw = basara::text_overlay::measureLineWidth(uiFnt, creditTxt, fsz, sp);
                    const float padX = 12.0f;
                    const float padY = 6.0f;
                    const int boxW = static_cast<int>(std::ceil(tw + padX * 2.0f));
                    const int boxH = static_cast<int>(std::ceil(fsz + padY * 2.0f));
                    const int bx = std::max(12, GetScreenWidth() - boxW - 16);
                    const int by = std::max(12, GetScreenHeight() - boxH - 14);
                    DrawRectangle(bx, by, boxW, boxH, Color{14, 17, 24, static_cast<unsigned char>(210.0f * alpha)});
                    DrawRectangleLines(bx, by, boxW, boxH, Color{217, 174, 87, static_cast<unsigned char>(165.0f * alpha)});
                    basara::text_overlay::drawTextShadowed(
                        uiFnt, creditTxt, static_cast<float>(bx) + padX, static_cast<float>(by) + padY, fsz, sp,
                        Color{242, 236, 222, static_cast<unsigned char>(255.0f * alpha)});
                }
            }
            std::string toastMsg;
            if (ps2x::bug_catcher::getActiveToast(toastMsg))
            {
                const int fontSize = 18;
                const int textW = MeasureText(toastMsg.c_str(), fontSize);
                const int padX = 12;
                const int padY = 8;
                const int boxW = std::min(std::max(120, GetScreenWidth() - 24), textW + padX * 2);
                const int boxH = fontSize + padY * 2;
                DrawRectangle(12, 12, boxW, boxH, Color{15, 20, 28, 224});
                DrawRectangleLines(12, 12, boxW, boxH, Color{90, 200, 255, 255});
                DrawText(toastMsg.c_str(), 12 + padX, 12 + padY, fontSize, Color{240, 248, 255, 255});
            }
        }
#endif
        rlDrawRenderBatchActive();

#if !defined(PLATFORM_VITA)
        auto exportScreenPng = [](const std::filesystem::path &outPng) -> bool
        {
            std::error_code ec;
            if (!outPng.parent_path().empty())
                std::filesystem::create_directories(outPng.parent_path(), ec);
            Image shot = LoadImageFromScreen();
            bool ok = false;
            if (shot.data != nullptr && shot.width > 0 && shot.height > 0)
            {
                ok = ExportImage(shot, outPng.string().c_str());
                UnloadImage(shot);
            }
            return ok;
        };
        if (manualCaptureNow && rt != nullptr)
        {
            const std::filesystem::path dir = readyManualDir.empty()
                                                  ? ps2x::bug_catcher::prepareManualBundleDir()
                                                  : readyManualDir;
            const bool shotOk = exportScreenPng(dir / "screenshot.png");
            std::string err;
            ps2x::bug_catcher::finalizeManualBundle(*rt, dir, shotOk, err);
        }
        if (autoShotNow)
        {
            exportScreenPng(pendingAutoPng);
            ps2x::bug_catcher::setToast(pendingAutoToast, 3.0);
        }
        if (pineSnapNow && rt != nullptr)
        {
            const bool ok = exportScreenPng(pineSnapPath);
            if (uint8_t *rd = rt->memory().getRDRAM())
            {
                const uint32_t ack = ok ? 0xB252FFFFu : 0xB252FFFEu;
                std::memcpy(rd + 0x0007FF88u, &ack, 4u);
            }
        }
#endif
        {
            static const char *s_winSnapPrefix = std::getenv("BASARA_WIN_SNAP_PREFIX");
            static const uint32_t s_winSnapEvery = []() -> uint32_t {
                if (const char *env = std::getenv("BASARA_WIN_SNAP_EVERY"); env && *env)
                    return static_cast<uint32_t>(std::strtoul(env, nullptr, 10));
                return 0u;
            }();
            static const uint64_t s_winSnapAfter = []() -> uint64_t {
                if (const char *env = std::getenv("BASARA_WIN_SNAP_AFTER"); env && *env)
                    return static_cast<uint64_t>(std::strtoull(env, nullptr, 10));
                return 0u;
            }();
            static uint32_t s_winSnapsSaved = 0u;
            static uint64_t s_lastWinSnapTick = UINT64_MAX;
            if (s_winSnapEvery > 0u && s_winSnapsSaved < 16u && vt > 0u &&
                vt >= s_winSnapAfter && (vt % s_winSnapEvery) == 0u && vt != s_lastWinSnapTick)
            {
                s_lastWinSnapTick = vt;
                const std::string pfx = (s_winSnapPrefix && *s_winSnapPrefix) ? std::string(s_winSnapPrefix) : ([]() {
                    const auto dir = basara::recomp_launcher::dataLogDir();
                    std::error_code ec;
                    std::filesystem::create_directories(dir, ec);
                    return (dir / "win_vsync_").string();
                })();
                const std::string path = pfx + std::to_string(vt) + ".png";
                TakeScreenshot(path.c_str());
                ++s_winSnapsSaved;
            }
        }
        EndDrawing();
    }

    void runGsReplayLoop(PS2Runtime *rt,
                         Texture2D &frameTex,
                         const std::function<void()> &drawOverlay)
    {
        using namespace std::chrono;
        const ps2x::gs_dump::ReplayConfig cfg = ps2x::gs_dump::getReplayConfig();
        ps2x::gs_dump::DumpData dump{};
        std::string loadError;
        if (!ps2x::gs_dump::loadDumpFile(std::filesystem::path(cfg.filePath), dump, loadError))
        {
            std::cerr << "[gs-replay] Error: " << loadError << std::endl;
            ps2x::gs_dump::setReplayActive(false);
            return;
        }

        const uint32_t totalFrames = static_cast<uint32_t>(dump.frameEndPacketIndices.size());
        const uint32_t totalPackets = static_cast<uint32_t>(dump.packets.size());
        if (totalFrames == 0u || totalPackets == 0u)
        {
            std::cerr << "[gs-replay] Error: GS dump contains no frames" << std::endl;
            ps2x::gs_dump::setReplayActive(false);
            return;
        }

        std::atomic<bool> replayThreadFinished{false};
        std::atomic<uint64_t> replayVsyncTick{0u};
        std::atomic<uint64_t> displayedVsyncTick{0u};
        std::atomic<bool> replayFirstFrameReady{false};

        auto publishSnapshot = [&](uint32_t curFrame, uint32_t curPkt, uint64_t renderedCount)
        {
            ps2x::gs_dump::ReplaySnapshot snap{};
            snap.active = true;
            snap.currentFrame = curFrame;
            snap.totalFrames = totalFrames;
            snap.currentPacket = curPkt;
            snap.totalPackets = totalPackets;
            snap.totalRenderedFrames = renderedCount;
            snap.crc = dump.crc;
            snap.serial = dump.serial;
            snap.filePath = cfg.filePath;
            ps2x::gs_dump::updateReplayStats(snap);
        };
        publishSnapshot(0u, 0u, 0u);

        struct PausedSettingsSnapshot
        {
            float upscale = 1.0f;
            bool trueWide = false;
            bool hud43 = false;
            bool bloom = false;
            float cas = 0.0f;
            int aniso = 0;
            bool fxaa = false;
            bool shadeBoost = false;
            int brightness = 50;
            int contrast = 50;
            int saturation = 50;
            int gamma = 50;
            int presentFilter = 1;
            int spriteUpscale = 0;
            bool mipmaps3d = true;
            int ssao = 0;
            bool hdrBloom = false;
            int tonemap = 0;
            int postPreset = 0;

            static PausedSettingsSnapshot capture()
            {
                PausedSettingsSnapshot s{};
                s.upscale = basara::settings::upscale();
                s.trueWide = basara::settings::trueWidescreen3d();
                s.hud43 = basara::settings::keepHud43();
                s.bloom = basara::settings::halfPixelBloom();
                s.cas = basara::settings::casSharpen();
                s.aniso = basara::settings::anisotropy();
                s.fxaa = basara::settings::fxaa();
                s.shadeBoost = basara::settings::shadeBoost();
                s.brightness = basara::settings::brightness();
                s.contrast = basara::settings::contrast();
                s.saturation = basara::settings::saturation();
                s.gamma = basara::settings::gamma();
                s.presentFilter = basara::settings::presentFilter();
                s.spriteUpscale = basara::settings::spriteUpscale();
                s.mipmaps3d = basara::settings::mipmaps3d();
                s.ssao = basara::settings::ssao();
                s.hdrBloom = basara::settings::hdrBloom();
                s.tonemap = basara::settings::tonemap();
                s.postPreset = basara::settings::postPreset();
                return s;
            }
            bool operator==(const PausedSettingsSnapshot &o) const
            {
                return std::fabs(upscale - o.upscale) <= 1e-3f &&
                       trueWide == o.trueWide &&
                       hud43 == o.hud43 &&
                       bloom == o.bloom &&
                       std::fabs(cas - o.cas) <= 1e-3f &&
                       aniso == o.aniso &&
                       fxaa == o.fxaa &&
                       shadeBoost == o.shadeBoost &&
                       brightness == o.brightness &&
                       contrast == o.contrast &&
                       saturation == o.saturation &&
                       gamma == o.gamma &&
                       presentFilter == o.presentFilter &&
                       spriteUpscale == o.spriteUpscale &&
                       mipmaps3d == o.mipmaps3d &&
                       ssao == o.ssao &&
                       hdrBloom == o.hdrBloom &&
                       tonemap == o.tonemap &&
                       postPreset == o.postPreset;
            }
        };

        std::thread replayThread([&]()
        {
            ThreadNaming::SetCurrentThreadName("GsReplayThread");
            try
            {
                uint32_t curFrame = 0u;
                uint32_t pktCursor = 0u;
                uint64_t renderedCount = 0u;
                PausedSettingsSnapshot lastRenderedSettings = PausedSettingsSnapshot::capture();

                auto commitRenderedFrame = [&](uint32_t frameIdx, uint32_t endPktCursor)
                {
                    rt->gs().latchHostPresentationFrame();
                    const uint64_t newTick = replayVsyncTick.fetch_add(1u, std::memory_order_acq_rel) + 1u;
                    rt->memory().gs().vsyncTick.store(newTick, std::memory_order_release);
                    ++renderedCount;
                    lastRenderedSettings = PausedSettingsSnapshot::capture();
                    publishSnapshot(frameIdx, endPktCursor, renderedCount);
                    replayFirstFrameReady.store(true, std::memory_order_release);
                    return newTick;
                };

                auto replayFromStartToFrame = [&](uint32_t targetFrame) -> uint64_t
                {
                    targetFrame = std::min(targetFrame, totalFrames - 1u);
                    const PausedSettingsSnapshot curSettings = PausedSettingsSnapshot::capture();
                    if (replayFirstFrameReady.load(std::memory_order_acquire) &&
                        std::fabs(curSettings.upscale - lastRenderedSettings.upscale) > 1e-3f)
                    {
                        // GSHwBackend updates internal scale at end of Present(); flush one Present first.
                        rt->gs().latchHostPresentationFrame();
                    }

                    std::string err;
                    if (!ps2x::gs_dump::restoreInitialStateToGs(rt->gs(), rt->memory().gs(), dump, err))
                    {
                        std::cerr << "[gs-replay] Error restoring initial GS state: " << err << std::endl;
                        return 0u;
                    }

                    pktCursor = 0u;
                    for (uint32_t f = 0u; f <= targetFrame; ++f)
                    {
                        const uint32_t endPkt = dump.frameEndPacketIndices[f];
                        while (pktCursor <= endPkt && pktCursor < totalPackets)
                        {
                            ps2x::gs_dump::applyReplayPacket(rt->gs(), rt->memory().gs(), dump, dump.packets[pktCursor]);
                            ++pktCursor;
                        }
                    }
                    curFrame = targetFrame;
                    return commitRenderedFrame(curFrame, pktCursor);
                };

                auto advanceNextFrame = [&]() -> uint64_t
                {
                    if (curFrame + 1u < totalFrames)
                    {
                        const uint32_t nextFrame = curFrame + 1u;
                        const uint32_t endPkt = dump.frameEndPacketIndices[nextFrame];
                        while (pktCursor <= endPkt && pktCursor < totalPackets)
                        {
                            ps2x::gs_dump::applyReplayPacket(rt->gs(), rt->memory().gs(), dump, dump.packets[pktCursor]);
                            ++pktCursor;
                        }
                        curFrame = nextFrame;
                        return commitRenderedFrame(curFrame, pktCursor);
                    }
                    const auto curSnap = ps2x::gs_dump::getReplaySnapshot();
                    if (!curSnap.loop && cfg.exitAfterFrames == 0u)
                    {
                        ps2x::gs_dump::setReplayPaused(true);
                        return 0u;
                    }
                    return replayFromStartToFrame(0u);
                };

                auto waitUntilDisplayed = [&](uint64_t targetTick)
                {
                    const auto waitDeadline = steady_clock::now() + milliseconds(500);
                    while (!rt->isStopRequested() &&
                           displayedVsyncTick.load(std::memory_order_acquire) < targetTick &&
                           steady_clock::now() < waitDeadline)
                    {
                        std::this_thread::sleep_for(milliseconds(1));
                    }
                };

                uint64_t lastTick = replayFromStartToFrame(0u);
                if (cfg.exitAfterFrames > 0u && lastTick > 0u)
                    waitUntilDisplayed(lastTick);
                auto nextFrameTime = steady_clock::now() + microseconds(16667);

                while (!rt->isStopRequested())
                {
                    if (cfg.exitAfterFrames > 0u && renderedCount >= cfg.exitAfterFrames)
                    {
                        waitUntilDisplayed(lastTick);
                        break;
                    }

                    if (ps2x::gs_dump::consumeReplayRestartRequest())
                    {
                        lastTick = replayFromStartToFrame(0u);
                        nextFrameTime = steady_clock::now() + microseconds(16667);
                        continue;
                    }

                    const auto snap = ps2x::gs_dump::getReplaySnapshot();
                    const bool stepped = ps2x::gs_dump::consumeReplayStepRequest();
                    const bool rerenderReq = ps2x::gs_dump::consumeReplayRerenderRequest();

                    if (snap.paused && !stepped)
                    {
                        const PausedSettingsSnapshot curSettings = PausedSettingsSnapshot::capture();
                        if (rerenderReq || !(curSettings == lastRenderedSettings))
                        {
                            lastTick = replayFromStartToFrame(curFrame);
                        }
                        else
                        {
                            std::this_thread::sleep_for(milliseconds(16));
                        }
                        nextFrameTime = steady_clock::now() + microseconds(16667);
                        continue;
                    }

                    if (stepped)
                    {
                        lastTick = advanceNextFrame();
                        if (cfg.exitAfterFrames > 0u && lastTick > 0u)
                            waitUntilDisplayed(lastTick);
                        nextFrameTime = steady_clock::now() + microseconds(16667);
                        continue;
                    }

                    const auto now = steady_clock::now();
                    if (cfg.exitAfterFrames == 0u && now < nextFrameTime)
                    {
                        std::this_thread::sleep_for(milliseconds(2));
                        continue;
                    }
                    if (now - nextFrameTime > milliseconds(100))
                        nextFrameTime = now;
                    nextFrameTime += microseconds(16667);

                    lastTick = advanceNextFrame();
                    if (cfg.exitAfterFrames > 0u && lastTick > 0u)
                        waitUntilDisplayed(lastTick);
                }
            }
            catch (const std::exception &e)
            {
                std::cerr << "[gs-replay] ReplayThread exception: " << e.what() << std::endl;
            }
            catch (...)
            {
                std::cerr << "[gs-replay] ReplayThread unknown exception" << std::endl;
            }
            replayThreadFinished.store(true, std::memory_order_release);
        });

        while (!rt->isStopRequested())
        {
            uint32_t presentWidth = FB_WIDTH;
            uint32_t presentHeight = DEFAULT_DISPLAY_HEIGHT;
            Texture2D drawTex = frameTex;
            const uint64_t uploadedTick = UploadFrame(frameTex, drawTex, rt, presentWidth, presentHeight);
            presentHostWindowFrame(rt, drawTex, presentWidth, presentHeight, uploadedTick, drawOverlay);
            displayedVsyncTick.store(uploadedTick, std::memory_order_release);

            if (WindowShouldClose())
            {
                rt->requestStop();
                break;
            }
            if (replayThreadFinished.load(std::memory_order_acquire) &&
                uploadedTick >= replayVsyncTick.load(std::memory_order_acquire))
            {
                break;
            }
        }

        rt->requestStop();
        if (replayThread.joinable())
            replayThread.join();
        ps2x::gs_dump::setReplayActive(false);
    }
}

void PS2Runtime::run()
{
    m_stopRequested.store(false, std::memory_order_relaxed);
    if (ps2x::gs_dump::getReplayConfig().enabled)
    {
        Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, BLANK);
        Texture2D frameTex = LoadTextureFromImage(blank);
        UnloadImage(blank);
        runGsReplayLoop(this, frameTex, [this]()
                        {
                            if (m_debugUiInitialized && m_debugUiDrawCallback)
                            {
                                m_debugUiDrawCallback(*this, m_debugUiUserData);
                            }
                        });
        if (m_debugUiInitialized && m_debugUiShutdownCallback)
        {
            m_debugUiShutdownCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = false;
        }
        ps2x::pcsx2_gs::shutdown();
        GSSharedPresent::ShutdownHost();
        basara::text_overlay::shutdown();
        shutdownHostScaleShader();
        UnloadTexture(frameTex);
        CloseWindow();
        RUNTIME_LOG("[gs-replay] exiting replay loop");
        return;
    }

    ps2x::bug_catcher::registerEntryGuesser(&guessMipsEntryFromTable);
    ps2x::gs_dump::initEnvCaptureFromConfig("SLPM-66848", 0u);
    ps2_stubs::resetSifState();
    resetIop();
    ps2_stubs::resetAudioStubState();
    ps2_stubs::resetMpegStubState();
    initializeEeKernelState(m_memory.getRDRAM());
    ps2ArmZeroPageGuard(true);
    ps2x::pine::syncRuntimeState(basara::settings::pineEnabled(),
                                 basara::settings::pineSlot(),
                                 m_memory.getRDRAM(),
                                 m_memory.getScratchpad(),
                                 ps2x::pine::EmuStatus::Running);
    m_cpuContext.r[4] = _mm_setzero_si128();
    m_cpuContext.r[5] = _mm_setzero_si128();
    m_cpuContext.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(PS2_RAM_SIZE - 0x10u));
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);
    m_debugRa.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)), std::memory_order_relaxed);
    m_debugSp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[29], 0)), std::memory_order_relaxed);
    m_debugGp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[28], 0)), std::memory_order_relaxed);

    RUNTIME_LOG("Starting execution at address 0x" << std::hex << m_cpuContext.pc << std::dec);

    // A blank image to use as a framebuffer
    Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, BLANK);
    Texture2D frameTex = LoadTextureFromImage(blank);
    UnloadImage(blank);

    std::atomic<bool> gameThreadFinished{false};
    HostSpu2Output spu2Output;
    spu2Output.start();

    std::thread gameThread([&]()
                           {
        ThreadNaming::SetCurrentThreadName("GameThread");
        ps2x::audio::boostCurrentThreadPriority(1);
        try
        {
            m_eeScheduler->reset(m_memory.getRDRAM(), m_cpuContext);
            m_eeScheduler->run();
            uint32_t pc = m_debugPc.load(std::memory_order_relaxed);
            RUNTIME_LOG("Game thread returned. PC=0x" << std::hex << pc
                      << " RA=0x" << static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)) << std::dec << std::endl);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Error during program execution: " << e.what() << std::endl;
        }
        catch (...)
        {
            std::cerr << "Error during program execution: unknown exception" << std::endl;
        }
        gameThreadFinished.store(true, std::memory_order_release); });

    uint64_t tick = 0;
    uint64_t watchdogLastVsync = 0u;
    auto watchdogLastAdvance = std::chrono::steady_clock::now();
    bool watchdogTriggeredThisStall = false;
    auto prevLoopTime = watchdogLastAdvance;
    double emaFps = 60.0;
    double guestEmaFps = 60.0;
    uint32_t hostWindowFrames = 0u;
    auto hostWindowLastTime = watchdogLastAdvance;
    uint64_t guestWindowLastTick = m_eeScheduler->currentVSyncTick();
    auto guestWindowLastTime = watchdogLastAdvance;
    double worstFrameMs = 0.0;
    uint32_t consecutiveSlowFrames = 0u;
    static const bool s_hostLockToGuestPresent = []()
    {
        const char *env = std::getenv("BASARA_HOST_LOCK_TO_GUEST_PRESENT");
        return !(env && env[0] == '0');
    }();
    static const uint64_t s_testManualAfter = []() -> uint64_t {
        if (const char *v = std::getenv("BASARA_TEST_BUG_MANUAL_AFTER"); v && *v)
            return static_cast<uint64_t>(std::strtoull(v, nullptr, 10));
        return 0u;
    }();
    static const uint64_t s_testAutoAfter = []() -> uint64_t {
        if (const char *v = std::getenv("BASARA_TEST_BUG_AUTO_AFTER"); v && *v)
            return static_cast<uint64_t>(std::strtoull(v, nullptr, 10));
        return 0u;
    }();
    bool testManualFired = false;
    bool testAutoFired = false;
    bool wasPausedForHost = false;
    uint64_t lastPresentedSeq = 0u;
    while (!isStopRequested() && !gameThreadFinished.load(std::memory_order_acquire))
    {
        const bool pausedNow = basara::settings::isGamePaused();
        if (pausedNow && !wasPausedForHost)
        {
            void ps2SilenceAllHostPadActuators();
            ps2SilenceAllHostPadActuators();
        }
        PS2_IF_AGRESSIVE_LOGS({
            tick++;
            if ((tick % 120) == 0)
            {
                uint64_t curDma = m_memory.dmaStartCount();
                uint64_t curGif = m_memory.gifCopyCount();
                uint64_t curGs = m_memory.gsWriteCount();
                uint64_t curVif = m_memory.vifWriteCount();
                const GSRegisters &gs = m_memory.gs();
                const uint32_t dbgPc = m_debugPc.load(std::memory_order_relaxed);
                const uint32_t dbgRa = m_debugRa.load(std::memory_order_relaxed);
                const uint32_t dbgSp = m_debugSp.load(std::memory_order_relaxed);
                const uint32_t dbgGp = m_debugGp.load(std::memory_order_relaxed);
                const auto eeSnapshot = m_eeScheduler->snapshot();

                RUNTIME_LOG("[run:tick] tick=" << tick
                                               << " pc=0x" << std::hex << dbgPc
                                               << " ra=0x" << dbgRa
                                               << " sp=0x" << dbgSp
                                               << " gp=0x" << dbgGp
                                               << " dispfb1=0x" << gs.dispfb1
                                               << " display1=0x" << gs.display1
                                               << std::dec
                                               << " activeThreads=" << eeSnapshot.threads.size()
                                               << " dma=" << curDma
                                               << " gif=" << curGif
                                               << " gsw=" << curGs
                                               << " vif=" << curVif
                                               << " interp=" << ps2_interpreter::interpretedInstructionCount()
                                               << std::endl);
                for (const auto &th : eeSnapshot.threads)
                {
                    RUNTIME_LOG("  [ee-thread] id=" << th.id
                                << " st=" << static_cast<int>(th.status)
                                << " pc=0x" << std::hex << th.pc
                                << " ra=0x" << th.ra
                                << " sp=0x" << th.sp
                                << " wait=" << static_cast<int>(th.waitReason)
                                << " waitId=" << std::dec << th.waitId
                                << std::endl);
                }

            }
        });
        if (!pausedNow)
        {
            spu2Output.pump();
        }
        ps2x::pine::syncRuntimeState(basara::settings::pineEnabled(),
                                     basara::settings::pineSlot(),
                                     m_memory.getRDRAM(),
                                     m_memory.getScratchpad(),
                                     isStopRequested()
                                         ? ps2x::pine::EmuStatus::Shutdown
                                         : (pausedNow ? ps2x::pine::EmuStatus::Paused
                                                      : ps2x::pine::EmuStatus::Running));
        if (pausedNow)
        {
            lastPresentedSeq = ps2x::gs_present::currentPublishedSeq();
            if (!basara::settings::vsync())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
        }
        else if (!basara::settings::vsync() || s_hostLockToGuestPresent)
        {
            lastPresentedSeq = ps2x::gs_present::waitForNextFrame(lastPresentedSeq, 25u);
        }
        else
        {
            lastPresentedSeq = ps2x::gs_present::currentPublishedSeq();
        }
        uint32_t presentWidth = FB_WIDTH;
        uint32_t presentHeight = DEFAULT_DISPLAY_HEIGHT;
        Texture2D drawTex = frameTex;
        const bool wasFullscreenNow = IsWindowFullscreen() || IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
        const uint64_t uploadedTick = UploadFrame(frameTex, drawTex, this, presentWidth, presentHeight);
        const bool isFullscreenNow = IsWindowFullscreen() || IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
        const bool fullscreenTransitioned = (isFullscreenNow != wasFullscreenNow);
        {
            const auto nowClock = std::chrono::steady_clock::now();
            const uint64_t curVsync = m_eeScheduler->currentVSyncTick();
            if (pausedNow || wasPausedForHost)
            {
                prevLoopTime = nowClock;
                hostWindowFrames = 0u;
                hostWindowLastTime = nowClock;
                guestWindowLastTick = curVsync;
                guestWindowLastTime = nowClock;
                consecutiveSlowFrames = 0u;
                watchdogLastVsync = curVsync;
                watchdogLastAdvance = nowClock;
                watchdogTriggeredThisStall = false;
                ps2x::bug_catcher::updatePerfStats(emaFps, guestEmaFps, 0.0, worstFrameMs, 0u);
                ps2x::bug_catcher::drainPendingAsyncAnomalies();
            }
            else
            {
                const double frameMs = std::chrono::duration<double, std::milli>(nowClock - prevLoopTime).count();
                prevLoopTime = nowClock;
                if (frameMs > 0.05 && !fullscreenTransitioned)
                {
                    ++hostWindowFrames;
                    const double hostWindowMs = std::chrono::duration<double, std::milli>(nowClock - hostWindowLastTime).count();
                    if (hostWindowMs >= 250.0)
                    {
                        const double instWindowFps = (static_cast<double>(hostWindowFrames) * 1000.0) / hostWindowMs;
                        emaFps = emaFps * 0.6 + instWindowFps * 0.4;
                        hostWindowFrames = 0u;
                        hostWindowLastTime = nowClock;
                    }
                    worstFrameMs = std::max(worstFrameMs, frameMs);
                }
                const double guestWindowMs = std::chrono::duration<double, std::milli>(nowClock - guestWindowLastTime).count();
                if (guestWindowMs >= 250.0)
                {
                    const uint64_t deltaTicks = (curVsync >= guestWindowLastTick) ? (curVsync - guestWindowLastTick) : 0u;
                    const double instGuestFps = (deltaTicks * 1000.0) / guestWindowMs;
                    guestEmaFps = guestEmaFps * 0.7 + instGuestFps * 0.3;
                    guestWindowLastTick = curVsync;
                    guestWindowLastTime = nowClock;
                }
                if (curVsync > 120u && frameMs > 80.0 && frameMs < 2000.0 && !fullscreenTransitioned)
                {
                    ++consecutiveSlowFrames;
                    if (consecutiveSlowFrames == 3u)
                    {
                        ps2x::bug_catcher::updatePerfStats(emaFps, guestEmaFps, frameMs, worstFrameMs, consecutiveSlowFrames);
                        ps2x::bug_catcher::reportAutoAnomaly(
                            ps2x::bug_catcher::TriggerKind::FrameStutter,
                            curVsync / 60u,
                            "3+ consecutive slow frames > 80ms (last=" + std::to_string(frameMs) +
                                "ms, vsync=" + std::to_string(curVsync) + ")");
                    }
                }
                else if (frameMs <= 80.0)
                {
                    consecutiveSlowFrames = 0u;
                }
                ps2x::bug_catcher::updatePerfStats(emaFps, guestEmaFps, frameMs, worstFrameMs, consecutiveSlowFrames);

                if (curVsync != watchdogLastVsync)
                {
                    watchdogLastVsync = curVsync;
                    watchdogLastAdvance = nowClock;
                    watchdogTriggeredThisStall = false;
                }
                else if (curVsync > 10u && !watchdogTriggeredThisStall &&
                         std::chrono::duration_cast<std::chrono::milliseconds>(nowClock - watchdogLastAdvance).count() >= 3000)
                {
                    extern const char *basaraGsHwLastOp() noexcept;
                    watchdogTriggeredThisStall = true;
                    const char *gsOp = basaraGsHwLastOp();
                    ps2x::bug_catcher::reportAutoAnomaly(
                        ps2x::bug_catcher::TriggerKind::HangWatchdog,
                        curVsync,
                        "VSync stalled >= 3000ms at vsyncTick=" + std::to_string(curVsync) +
                            " gsOp=" + std::string(gsOp ? gsOp : "null"));
                }

                if (s_testManualAfter > 0u && !testManualFired && curVsync >= s_testManualAfter)
                {
                    testManualFired = true;
                    ps2x::bug_catcher::requestManualCapture();
                }
                if (s_testAutoAfter > 0u && !testAutoFired && curVsync >= s_testAutoAfter)
                {
                    testAutoFired = true;
                    ps2x::bug_catcher::reportGsAnomaly(
                        ps2x::bug_catcher::TriggerKind::GsSkippedPrim,
                        curVsync,
                        "simulated GS_PRIM_POINT skippedPrim anomaly at vsyncTick=" + std::to_string(curVsync));
                }
                ps2x::bug_catcher::drainPendingAsyncAnomalies();
            }
        }
        wasPausedForHost = pausedNow;
        presentHostWindowFrame(this, drawTex, presentWidth, presentHeight, uploadedTick, [this]()
                               {
                                   if (m_debugUiInitialized && m_debugUiDrawCallback)
                                   {
                                       m_debugUiDrawCallback(*this, m_debugUiUserData);
                                   }
                               });

        if (WindowShouldClose())
        {
            RUNTIME_LOG("[run] window close requested, breaking out of loop");
            requestStop();
            break;
        }
    }

    requestStop();
    ps2x::pine::setRuntimeStatus(ps2x::pine::EmuStatus::Shutdown);
    void ps2SilenceAllHostPadActuators();
    ps2SilenceAllHostPadActuators();
    if (gameThread.joinable())
    {
        gameThread.join();
    }
    ps2x::mtvu::detach(&m_memory);
    ps2x::pine::shutdown();

    spu2Output.stop();
    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }
    ps2x::pcsx2_gs::shutdown();
    GSSharedPresent::ShutdownHost();
    ps2ReleaseHostMouseCapture();
    basara::discord_rpc::shutdown();
    basara::text_overlay::shutdown();
    shutdownHostScaleShader();
    UnloadTexture(frameTex);
    CloseWindow();

    RUNTIME_LOG("[run] exiting loop");
}
