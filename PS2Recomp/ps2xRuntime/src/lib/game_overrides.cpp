#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "ps2_runtime_calls.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "ps2_log.h"
#include "runtime/basara_settings.h"
#include "runtime/ee_scheduler.h"
#include "runtime/host_archive_cache.h"
#include "runtime/subtitle_overlay.h"
#include "runtime/basara_text_localizer.h"
#include "ThreadNaming.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ps2_stubs
{
    bool ps2HostCdResolveGuestPath(const uint8_t *rdram,
                                   uint32_t pathAddr,
                                   std::filesystem::path &hostPathOut,
                                   uint32_t &sizeOut);
}

namespace
{
    std::mutex &registryMutex()
    {
        static std::mutex mutex;
        return mutex;
    }

    std::vector<ps2_game_overrides::Descriptor> &descriptorRegistry()
    {
        static std::vector<ps2_game_overrides::Descriptor> registry;
        return registry;
    }

    bool equalsIgnoreCaseAscii(std::string_view lhs, std::string_view rhs)
    {
        if (lhs.size() != rhs.size())
        {
            return false;
        }

        for (size_t i = 0; i < lhs.size(); ++i)
        {
            const auto l = static_cast<unsigned char>(lhs[i]);
            const auto r = static_cast<unsigned char>(rhs[i]);
            if (std::tolower(l) != std::tolower(r))
            {
                return false;
            }
        }

        return true;
    }

    std::string basenameFromPath(const std::string &path)
    {
        std::error_code ec;
        const std::filesystem::path fsPath(path);
        const std::filesystem::path leaf = fsPath.filename();
        if (leaf.empty())
        {
            return path;
        }
        return leaf.string();
    }

    std::optional<PS2Runtime::RecompiledFunction> resolveHandlerByName(std::string_view handlerName)
    {
        const std::string_view resolvedSyscall = ps2_runtime_calls::resolveSyscallName(handlerName);
        if (!resolvedSyscall.empty())
        {
#define PS2_RESOLVE_SYSCALL(name)                   \
    if (resolvedSyscall == std::string_view{#name}) \
    {                                               \
        return &ps2_syscalls::name;                 \
    }
            PS2_SYSCALL_LIST(PS2_RESOLVE_SYSCALL)
#undef PS2_RESOLVE_SYSCALL
        }

        const std::string_view resolvedStub = ps2_runtime_calls::resolveStubName(handlerName);
        if (!resolvedStub.empty())
        {
#define PS2_RESOLVE_STUB(name)                   \
    if (resolvedStub == std::string_view{#name}) \
    {                                            \
        return &ps2_stubs::name;                 \
    }
            PS2_STUB_LIST(PS2_RESOLVE_STUB)
#undef PS2_RESOLVE_STUB
        }

        return std::nullopt;
    }
}
namespace ps2_game_overrides
{
    AutoRegister::AutoRegister(const Descriptor &descriptor)
    {
        registerDescriptor(descriptor);
    }

    void registerDescriptor(const Descriptor &descriptor)
    {
        if (!descriptor.apply)
        {
            std::cerr << "[game_overrides] ignoring descriptor with null apply callback." << std::endl;
            return;
        }

        std::lock_guard<std::mutex> lock(registryMutex());
        descriptorRegistry().push_back(descriptor);
    }

    bool bindAddressHandler(PS2Runtime &runtime, uint32_t address, std::string_view handlerName)
    {
        const auto resolved = resolveHandlerByName(handlerName);
        if (!resolved.has_value())
        {
            std::cerr << "[game_overrides] unresolved handler '" << handlerName
                      << "' for address 0x" << std::hex << address << std::dec << std::endl;
            return false;
        }

        return runtime.replaceFunction(address, resolved.value());
    }

    void applyMatching(PS2Runtime &runtime,
                       const std::string &elfPath,
                       uint32_t entry,
                       uint32_t fileCrc32,
                       bool fileCrcValid)
    {

        std::vector<Descriptor> descriptors;
        {
            std::lock_guard<std::mutex> lock(registryMutex());
            descriptors = descriptorRegistry();
        }

        if (descriptors.empty())
        {
            return;
        }

        const std::string elfName = basenameFromPath(elfPath);
        size_t appliedCount = 0;
        for (const Descriptor &descriptor : descriptors)
        {
            if (!descriptor.apply)
            {
                continue;
            }

            if (descriptor.elfName && descriptor.elfName[0] != '\0')
            {
                if (!equalsIgnoreCaseAscii(descriptor.elfName, elfName))
                {
                    continue;
                }
            }

            if (descriptor.entry != 0u && descriptor.entry != entry)
            {
                continue;
            }

            if (descriptor.crc32 != 0u)
            {
                if (!fileCrcValid || fileCrc32 != descriptor.crc32)
                {
                    continue;
                }
            }

            const char *name = (descriptor.name && descriptor.name[0] != '\0')
                                   ? descriptor.name
                                   : "unnamed";
            RUNTIME_LOG("[game_overrides] applying '" << name << "'");
            descriptor.apply(runtime);
            ++appliedCount;
        }

        if (appliedCount > 0)
        {
            RUNTIME_LOG("[game_overrides] applied " << appliedCount << " matching override(s).");
        }
    }

    namespace
    {
        inline int32_t basaraFloatOrderKey(float f) noexcept
        {
            uint32_t u = 0u;
            std::memcpy(&u, &f, sizeof(u));
            if ((u & 0x7F800000u) == 0u)
                return 0;
            const int32_t mag = static_cast<int32_t>(u & 0x7FFFFFFFu);
            return (u & 0x80000000u) ? -mag : mag;
        }

        inline bool basaraFloatEq(float a, float b) noexcept
        {
            return basaraFloatOrderKey(a) == basaraFloatOrderKey(b);
        }

        inline bool basaraFloatLt(float a, float b) noexcept
        {
            return basaraFloatOrderKey(a) < basaraFloatOrderKey(b);
        }

        inline bool basaraFloatLe(float a, float b) noexcept
        {
            return basaraFloatOrderKey(a) <= basaraFloatOrderKey(b);
        }

        inline float basaraVuFix(float v) noexcept
        {
            if (!std::isfinite(v))
                return std::signbit(v) ? -3.4028235e38f : 3.4028235e38f;
            return v;
        }

        inline bool basaraReadBytes(const uint8_t *rdram, uint32_t addr, void *dst, size_t size) noexcept
        {
            const uint8_t *ptr = getConstMemPtr(rdram, addr);
            if (!ptr)
                return false;
            uint32_t offset = 0u;
            bool scratch = false;
            if (!ps2ResolveGuestPointer(addr, offset, scratch))
                return false;
            const uint32_t limit = scratch ? PS2_SCRATCHPAD_SIZE : PS2_RAM_SIZE;
            if (static_cast<uint64_t>(offset) + size <= static_cast<uint64_t>(limit))
            {
                std::memcpy(dst, ptr, size);
                return true;
            }
            auto *out = static_cast<uint8_t *>(dst);
            for (size_t i = 0; i < size; ++i)
            {
                const uint8_t *b = getConstMemPtr(rdram, addr + static_cast<uint32_t>(i));
                out[i] = b ? *b : 0u;
            }
            return true;
        }

        inline bool basaraWriteBytes(uint8_t *rdram, uint32_t addr, const void *src, size_t size) noexcept
        {
            uint8_t *ptr = getMemPtr(rdram, addr);
            if (!ptr)
                return false;
            uint32_t offset = 0u;
            bool scratch = false;
            if (!ps2ResolveGuestPointer(addr, offset, scratch))
                return false;
            const uint32_t limit = scratch ? PS2_SCRATCHPAD_SIZE : PS2_RAM_SIZE;
            if (static_cast<uint64_t>(offset) + size <= static_cast<uint64_t>(limit))
            {
                std::memcpy(ptr, src, size);
                return true;
            }
            const auto *in = static_cast<const uint8_t *>(src);
            for (size_t i = 0; i < size; ++i)
            {
                if (uint8_t *b = getMemPtr(rdram, addr + static_cast<uint32_t>(i)))
                    *b = in[i];
            }
            return true;
        }

        inline uint8_t basaraReadU8(const uint8_t *rdram, uint32_t addr) noexcept
        {
            uint8_t v = 0u;
            (void)basaraReadBytes(rdram, addr, &v, sizeof(v));
            return v;
        }

        inline uint16_t basaraReadU16(const uint8_t *rdram, uint32_t addr) noexcept
        {
            uint16_t v = 0u;
            (void)basaraReadBytes(rdram, addr, &v, sizeof(v));
            return v;
        }

        inline uint32_t basaraReadU32(const uint8_t *rdram, uint32_t addr) noexcept
        {
            uint32_t v = 0u;
            (void)basaraReadBytes(rdram, addr, &v, sizeof(v));
            return v;
        }

        inline uint64_t basaraReadU64(const uint8_t *rdram, uint32_t addr) noexcept
        {
            uint64_t v = 0ull;
            (void)basaraReadBytes(rdram, addr, &v, sizeof(v));
            return v;
        }

        inline void basaraWriteU8(uint8_t *rdram, uint32_t addr, uint8_t v) noexcept
        {
            (void)basaraWriteBytes(rdram, addr, &v, sizeof(v));
        }

        inline void basaraWriteU16(uint8_t *rdram, uint32_t addr, uint16_t v) noexcept
        {
            (void)basaraWriteBytes(rdram, addr, &v, sizeof(v));
        }

        inline void basaraWriteU32(uint8_t *rdram, uint32_t addr, uint32_t v) noexcept
        {
            (void)basaraWriteBytes(rdram, addr, &v, sizeof(v));
        }

        inline void basaraWriteU64(uint8_t *rdram, uint32_t addr, uint64_t v) noexcept
        {
            (void)basaraWriteBytes(rdram, addr, &v, sizeof(v));
        }

        inline float basaraReadFloat(const uint8_t *rdram, uint32_t addr) noexcept
        {
            const uint32_t bits = basaraReadU32(rdram, addr);
            float f = 0.0f;
            std::memcpy(&f, &bits, sizeof(f));
            return f;
        }

        inline void basaraWriteFloat(uint8_t *rdram, uint32_t addr, float v) noexcept
        {
            (void)basaraWriteBytes(rdram, addr, &v, sizeof(v));
        }

        inline bool isBasaraCutsceneActive(const uint8_t *rdram) noexcept
        {
            return (basaraReadU32(rdram, 0x0054444Cu) & 0x2000u) != 0u;
        }

        // Exact PS2 R5900 COP1-conformant implementation of sub_001007D8 (0x1007D8..0x100BC8):
        // 2D segment (p0 -> p1) vs grid edge (e0 -> e1) intersection test.
        // Uses PS2 sign-magnitude float ordering so exponent-255 values (+/-0x7FFFFFFF from div.s/0)
        // never evaluate as IEEE-754 unordered NaN on x86.
        bool basaraSegmentIntersectsEdgeImpl(float p0x, float p0z,
                                             float p1x, float p1z,
                                             float e0x, float e0z,
                                             float e1x, float e1z) noexcept
        {
            const float negOne = -1.0f;
            float f8 = negOne;
            float f9 = negOne;
            float f10 = 0.0f;
            float f11 = 0.0f;
            float f16 = 0.0f;
            float f17 = 0.0f;
            float f4 = p0z;

            if (basaraFloatEq(e0x, e1x))
            {
                f9 = e0x;
                if (basaraFloatLt(p0x, f9) && basaraFloatLt(p1x, f9))
                    return false;
                if (basaraFloatLt(f9, p0x) && basaraFloatLt(f9, p1x))
                    return false;
                if (!basaraFloatLt(e0z, e1z))
                {
                    f16 = e1z;
                    f11 = e0z;
                }
                else
                {
                    f16 = e0z;
                    f11 = e1z;
                }
                if (basaraFloatLt(p0z, f16) && basaraFloatLt(p1z, f16))
                    return false;
                f4 = p0z;
                if (basaraFloatLt(f11, f4) && basaraFloatLt(f11, p1z))
                    return false;
            }
            else if (basaraFloatEq(e0z, e1z))
            {
                f8 = e0z;
                if (basaraFloatLt(f4, f8) && basaraFloatLt(p1z, f8))
                    return false;
                if (basaraFloatLt(f8, f4) && basaraFloatLt(f8, p1z))
                    return false;
                if (!basaraFloatLt(e0x, e1x))
                {
                    f17 = e1x;
                    f10 = e0x;
                }
                else
                {
                    f17 = e0x;
                    f10 = e1x;
                }
                if (basaraFloatLt(p0x, f17) && basaraFloatLt(p1x, f17))
                    return false;
                if (basaraFloatLt(f10, p0x) && basaraFloatLt(f10, p1x))
                    return false;
            }

            const float f1_init = p0x;
            const float f0_init = p1x;
            const float f7 = f1_init;
            const float f3_init = f0_init;

            if (basaraFloatEq(f1_init, f0_init))
            {
                const float minZ = basaraFloatLt(f4, p1z) ? f4 : p1z;
                const float maxZ = basaraFloatLt(f4, p1z) ? p1z : f4;
                if (!basaraFloatEq(f8, negOne))
                {
                    if (basaraFloatLt(f1_init, f17) || basaraFloatLt(f10, f1_init) ||
                        basaraFloatLt(f8, minZ) || basaraFloatLt(maxZ, f8))
                        return false;
                    return true;
                }
                if (basaraFloatEq(f9, negOne))
                {
                    // Diagonal edge fallback (0x100B34) with dx == 0 -> div by 0 saturates to +-PS2_FLOAT_MAX
                }
                else
                {
                    if (!basaraFloatEq(f1_init, f9))
                        return false;
                    if (basaraFloatLt(f11, minZ) || basaraFloatLt(maxZ, f16))
                        return false;
                    return true;
                }
            }
            else if (basaraFloatEq(f4, p1z))
            {
                const float minX = basaraFloatLt(f7, f3_init) ? f7 : f3_init;
                const float maxX = basaraFloatLt(f7, f3_init) ? f3_init : f7;
                if (!basaraFloatEq(f9, negOne))
                {
                    if (basaraFloatLt(f4, f16) || basaraFloatLt(f11, f4) ||
                        basaraFloatLt(f9, minX) || basaraFloatLt(maxX, f9))
                        return false;
                    return true;
                }
                if (!basaraFloatEq(f8, negOne))
                {
                    if (!basaraFloatEq(f4, f8))
                        return false;
                    if (basaraFloatLt(f10, minX) || basaraFloatLt(maxX, f17))
                        return false;
                    return true;
                }
            }

            // General diagonal ray intersection (0x100B30..0x100BBC)
            const float prod1 = ps2_fmul(f7, p1z);
            const float prod0 = ps2_fmul(f3_init, f4);
            const float dx = ps2_fsub(f3_init, f7);
            const float dz = ps2_fsub(p1z, f4);
            const float cross = ps2_fsub(prod0, prod1);
            const float slope = ps2_fdiv(dz, dx);
            const float intercept = ps2_fdiv(cross, dx);

            if (!basaraFloatEq(f9, negOne))
            {
                const float zAtEdge = ps2_fadd(ps2_fmul(slope, f9), intercept);
                if (basaraFloatLt(zAtEdge, f16) || basaraFloatLt(f11, zAtEdge))
                    return false;
                return true;
            }
            if (!basaraFloatEq(f8, negOne))
            {
                const float xAtEdge = ps2_fdiv(ps2_fsub(f8, intercept), slope);
                if (basaraFloatLt(xAtEdge, f17) || basaraFloatLt(f10, xAtEdge))
                    return false;
                return true;
            }
            return false;
        }

        void basaraSegmentIntersectsEdge_0x1007D8(uint8_t *rdram, R5900Context *ctx, PS2Runtime * /*runtime*/)
        {
            const uint32_t a0 = GPR_U32(ctx, 4);
            const uint32_t a1 = GPR_U32(ctx, 5);
            const bool hit = basaraSegmentIntersectsEdgeImpl(
                basaraReadFloat(rdram, a0 + 0u), basaraReadFloat(rdram, a0 + 8u),
                basaraReadFloat(rdram, a1 + 0u), basaraReadFloat(rdram, a1 + 8u),
                ctx->f[12], ctx->f[13], ctx->f[14], ctx->f[15]);
            SET_GPR_S32(ctx, 2, hit ? 1 : 0);
            ctx->pc = GPR_U32(ctx, 31);
        }

        // Clip a runaway ray (e.g. produced when an AOT caller failed to clamp a 0x7FFFFFFF PS2 max-float)
        // to the stage collision grid AABB in double precision so grid traversal remains faithful and bounded.
        bool clipRayToGridBox(double &x0, double &z0, double &x1, double &z1,
                              double minX, double minZ, double maxX, double maxZ) noexcept
        {
            const double dx = x1 - x0;
            const double dz = z1 - z0;
            double t0 = 0.0;
            double t1 = 1.0;
            auto clipAxis = [&](double p, double q) -> bool
            {
                if (std::fabs(p) < 1e-30)
                    return q >= 0.0;
                const double r = q / p;
                if (p < 0.0)
                {
                    if (r > t1) return false;
                    if (r > t0) t0 = r;
                }
                else
                {
                    if (r < t0) return false;
                    if (r < t1) t1 = r;
                }
                return true;
            };
            if (!clipAxis(-dx, x0 - minX) || !clipAxis(dx, maxX - x0) ||
                !clipAxis(-dz, z0 - minZ) || !clipAxis(dz, maxZ - z0))
            {
                return false;
            }
            const double origX0 = x0, origZ0 = z0;
            if (t0 > 0.0)
            {
                x0 = origX0 + t0 * dx;
                z0 = origZ0 + t0 * dz;
            }
            if (t1 < 1.0)
            {
                x1 = origX0 + t1 * dx;
                z1 = origZ0 + t1 * dz;
            }
            return true;
        }

        // Safe, PS2-conformant replacement for sub_00100BC8 (0x100BC8..0x100EC0):
        // Both callers in SLPM_668.48 (sub_00102390 at 0x1024B8 and sub_00102970 at 0x102A6C)
        // pass $a1 = $sp with saved $ra at 0x50($sp) -> exact stack capacity is 0x50 bytes
        // (1 uint16_t count + 39 uint16_t cell indices). Unclamped rays previously walked 1,350+
        // cells, smashing $ra (0x05980571) and wrapping past 0x02000000 into page 0.
        void basaraRayWalkCells_0x100BC8(uint8_t *rdram, R5900Context *ctx, PS2Runtime * /*runtime*/)
        {
            constexpr uint16_t kMaxStackCells = 39u; // 2 + 39 * 2 = 0x50 bytes (saved $ra sits at 0x50($sp))
            constexpr uint32_t kInvCellBits = 0x3BA3D70Au; // 0.005f (exact MIPS constant at 0x100BCC)
            const float invCellSize = std::bit_cast<float>(kInvCellBits);
            constexpr float kCellSize = 200.0f; // 0x43480000 at 0x100C2C

            const uint32_t stageColPtr = GPR_U32(ctx, 4);
            const uint32_t outBufAddr = GPR_U32(ctx, 5);
            const uint32_t startAddr = GPR_U32(ctx, 6);
            const uint32_t endAddr = GPR_U32(ctx, 7);

            const uint32_t gridHdr = basaraReadU32(rdram, stageColPtr + 0x840u);
            const uint16_t totalCells = gridHdr ? basaraReadU16(rdram, gridHdr + 0x2u) : 0u;
            const uint16_t gridWidth = gridHdr ? basaraReadU16(rdram, gridHdr + 0x4u) : 0u;
            if (gridHdr == 0u || gridWidth == 0u)
            {
                SET_GPR_S32(ctx, 2, 0);
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }

            float p0x = basaraReadFloat(rdram, startAddr + 0u);
            float p0z = basaraReadFloat(rdram, startAddr + 8u);
            float p1x = basaraReadFloat(rdram, endAddr + 0u);
            float p1z = basaraReadFloat(rdram, endAddr + 8u);

            double d0x = ps2_to_double(p0x);
            double d0z = ps2_to_double(p0z);
            double d1x = ps2_to_double(p1x);
            double d1z = ps2_to_double(p1z);

            static const bool s_jumpDiag = []()
            {
                const char *env = std::getenv("BASARA_JUMP_DIAG");
                return env != nullptr && env[0] != '\0' && env[0] != '0';
            }();
            if (s_jumpDiag)
            {
                static std::atomic<uint32_t> s_diagCount{0u};
                const bool usesScratch = ps2IsScratchpadAddress(startAddr) ||
                                         ps2IsScratchpadAddress(endAddr) ||
                                         ps2IsScratchpadAddress(outBufAddr);
                if (usesScratch)
                {
                    const uint32_t idx = s_diagCount.fetch_add(1u, std::memory_order_relaxed);
                    if (idx < 12u || (idx % 2000u) == 0u)
                    {
                        std::fprintf(stderr,
                                     "[basara-jump-diag] ray #%u start=0x%08x(%.1f,%.1f) end=0x%08x(%.1f,%.1f) grid=%ux%u\n",
                                     idx, startAddr, d0x, d0z, endAddr, d1x, d1z,
                                     static_cast<unsigned>(gridWidth), static_cast<unsigned>(totalCells));
                    }
                }
            }

            const double gridMaxW = (gridWidth > 0u ? static_cast<double>(gridWidth) : 256.0) * 200.0;
            const uint32_t gridHeight = (gridWidth > 0u && totalCells > 0u)
                                            ? ((static_cast<uint32_t>(totalCells) + gridWidth - 1u) / gridWidth)
                                            : 256u;
            const double gridMaxH = static_cast<double>(gridHeight) * 200.0;

            if (ps2_fspecial(p0x) || ps2_fspecial(p0z) || ps2_fspecial(p1x) || ps2_fspecial(p1z) ||
                std::fabs(d1x - d0x) > 100000.0 || std::fabs(d1z - d0z) > 100000.0 ||
                d0x < -200.0 || d0z < -200.0 || d1x < -200.0 || d1z < -200.0 ||
                d0x > gridMaxW + 200.0 || d0z > gridMaxH + 200.0 ||
                d1x > gridMaxW + 200.0 || d1z > gridMaxH + 200.0)
            {
                static std::atomic<uint32_t> s_clipLogs{0u};
                if (std::fabs(d1x - d0x) > 100000.0 || std::fabs(d1z - d0z) > 100000.0 ||
                    ps2_fspecial(p0x) || ps2_fspecial(p0z) || ps2_fspecial(p1x) || ps2_fspecial(p1z))
                {
                    if (s_clipLogs.fetch_add(1u, std::memory_order_relaxed) < 8u)
                    {
                        std::fprintf(stderr,
                                     "[basara-ray-guard] clipped extreme ray p0=(%.2f,%.2f) p1=(%.2f,%.2f) grid=%ux%u\n",
                                     d0x, d0z, d1x, d1z, static_cast<unsigned>(gridWidth), static_cast<unsigned>(gridHeight));
                    }
                }
                if (!clipRayToGridBox(d0x, d0z, d1x, d1z, 0.0, 0.0,
                                      std::max(0.0, gridMaxW - 0.01), std::max(0.0, gridMaxH - 0.01)))
                {
                    SET_GPR_S32(ctx, 2, 0);
                    ctx->pc = GPR_U32(ctx, 31);
                    return;
                }
                p0x = ps2_from_double(d0x);
                p0z = ps2_from_double(d0z);
                p1x = ps2_from_double(d1x);
                p1z = ps2_from_double(d1z);
            }

            auto appendCell = [&](uint16_t cell) -> bool
            {
                const uint16_t count = basaraReadU16(rdram, outBufAddr);
                if (count >= kMaxStackCells)
                {
                    static std::atomic<uint32_t> s_capLogs{0u};
                    if (s_capLogs.fetch_add(1u, std::memory_order_relaxed) < 8u)
                    {
                        std::fprintf(stderr,
                                     "[basara-ray-guard] capped stack cell list at %u entries (out=0x%08x grid=%ux%u)\n",
                                     static_cast<unsigned>(kMaxStackCells), outBufAddr,
                                     static_cast<unsigned>(gridWidth), static_cast<unsigned>(gridHeight));
                    }
                    return false;
                }
                basaraWriteU16(rdram, outBufAddr, static_cast<uint16_t>(count + 1u));
                basaraWriteU16(rdram, outBufAddr + 2u + static_cast<uint32_t>(count) * 2u, cell);
                return true;
            };

            const uint16_t endCz = static_cast<uint16_t>(ps2_fpu_cvt_w_s(ps2_fmul(p1z, invCellSize)) & 0xFFFF);
            const uint16_t startCz = static_cast<uint16_t>(ps2_fpu_cvt_w_s(ps2_fmul(p0z, invCellSize)) & 0xFFFF);
            const uint16_t startCx = static_cast<uint16_t>(ps2_fpu_cvt_w_s(ps2_fmul(p0x, invCellSize)) & 0xFFFF);
            const uint16_t endCx = static_cast<uint16_t>(ps2_fpu_cvt_w_s(ps2_fmul(p1x, invCellSize)) & 0xFFFF);

            uint16_t curCell = static_cast<uint16_t>((startCz * gridWidth + startCx) & 0xFFFFu);
            const uint16_t endCell = static_cast<uint16_t>((endCz * gridWidth + endCx) & 0xFFFFu);

            if (!appendCell(curCell) || curCell == endCell)
            {
                SET_GPR_S32(ctx, 2, 0);
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }

            float cellMinX = ps2_fmul(static_cast<float>(static_cast<int32_t>(startCx)), kCellSize);
            float cellMinZ = ps2_fmul(static_cast<float>(static_cast<int32_t>(startCz)), kCellSize);
            const float dx = ps2_fsub(p1x, p0x);
            const float dz = ps2_fsub(p1z, p0z);

            while (curCell != endCell)
            {
                uint32_t edgeMask = 0u;
                const float cellMaxZ = ps2_fadd(cellMinZ, kCellSize);
                const float cellMaxX = ps2_fadd(cellMinX, kCellSize);

                if (basaraFloatLt(dx, 0.0f))
                {
                    if (basaraSegmentIntersectsEdgeImpl(p0x, p0z, p1x, p1z, cellMinX, cellMinZ, cellMinX, cellMaxZ))
                        edgeMask = 1u;
                }
                else
                {
                    if (basaraSegmentIntersectsEdgeImpl(p0x, p0z, p1x, p1z, cellMaxX, cellMinZ, cellMaxX, cellMaxZ))
                        edgeMask = 4u;
                }

                if (basaraFloatLt(dz, 0.0f))
                {
                    if (basaraSegmentIntersectsEdgeImpl(p0x, p0z, p1x, p1z, cellMaxX, cellMinZ, cellMinX, cellMinZ))
                        edgeMask |= 8u;
                }
                else
                {
                    if (basaraSegmentIntersectsEdgeImpl(p0x, p0z, p1x, p1z, cellMinX, cellMaxZ, cellMaxX, cellMaxZ))
                        edgeMask |= 2u;
                }

                if (edgeMask == 0u)
                {
                    (void)appendCell(endCell);
                    break;
                }

                if (edgeMask & 1u)
                {
                    curCell = static_cast<uint16_t>((curCell - 1u) & 0xFFFFu);
                    cellMinX = ps2_fsub(cellMinX, kCellSize);
                }
                else if (edgeMask & 4u)
                {
                    curCell = static_cast<uint16_t>((curCell + 1u) & 0xFFFFu);
                    cellMinX = cellMaxX;
                }

                if (edgeMask & 2u)
                {
                    curCell = static_cast<uint16_t>((curCell + gridWidth) & 0xFFFFu);
                    cellMinZ = cellMaxZ;
                }
                else if (edgeMask & 8u)
                {
                    curCell = static_cast<uint16_t>((curCell - gridWidth) & 0xFFFFu);
                    cellMinZ = ps2_fsub(cellMinZ, kCellSize);
                }

                if (!appendCell(curCell))
                    break;
            }

            SET_GPR_S32(ctx, 2, 0);
            ctx->pc = GPR_U32(ctx, 31);
        }

        // Sengoku Basara 2: Heroes (SLPM_668.48) projection/culling matrix builder called right after sceVu0ViewScreenMatrix
        // by sub_0010BEF0. Port of PCSX2 SLPM-66848_CA857E71.pnach render fix (0x0010D5C4..0x0010D5C8: 0.80f -> 0.60f):
        // due to MIPS delay slot at 0x10D73C after JAL 0x23C928(0,0), $f22 (0.80f*...) writes mat1[0][0] at $s2 + 0xD40.
        // Scaling +0xD40 by 0.75x when 16:9 Hor+ is active fixes 16:9 horizontal edge terrain clipping.
        PS2Runtime::RecompiledFunction s_origSub10D570 = nullptr;

        void basaraProjMatrix_0x10D570(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t camAddr = GPR_U32(ctx, 4);
            if (s_origSub10D570)
            {
                s_origSub10D570(rdram, ctx, runtime);
            }
            else
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }

            const float wsScale = basara::settings::widescreenHorizontalScale();
            const float fovScale = basara::settings::cameraFovScale();
            if (camAddr == 0u || (wsScale == 1.0f && fovScale == 1.0f))
            {
                return;
            }

            const float origD40 = basaraReadFloat(rdram, camAddr + 0xD40u);
            const float wideD40 = origD40 * wsScale * fovScale;
            basaraWriteBytes(rdram, camAddr + 0xD40u, &wideD40, sizeof(wideD40));
            if (fovScale != 1.0f)
            {
                const float origD54 = basaraReadFloat(rdram, camAddr + 0xD54u);
                const float fovD54 = origD54 * fovScale;
                basaraWriteBytes(rdram, camAddr + 0xD54u, &fovD54, sizeof(fovD54));
            }

            static const bool s_diag = []()
            {
                const char *env = std::getenv("BASARA_JUMP_DIAG");
                return env != nullptr && env[0] != '\0' && env[0] != '0';
            }();
            if (s_diag)
            {
                static std::atomic<uint32_t> s_wsCount{0u};
                const uint32_t n = s_wsCount.fetch_add(1u, std::memory_order_relaxed);
                if (n < 3u)
                {
                    std::fprintf(stderr, "[basara-widescreen] 0x10D570 #%u cam=0x%08x mat1[0][0]=%.5f->%.5f\n",
                                 n, camAddr, origD40, wideD40);
                }
            }
        }

        // Visual overhaul hooks for SLPM_668.48 (verified against SNR2 symbol table):
        // - 0x001803C0 cEmCtrl::EmMovePreparation: enemy fade (+0x9010) & clip (+0x9014) distance
        // - 0x00251688 cScroll::Move: stage prop VU1 fade-out distance (+0x30)
        // - 0x0010D2D0 cCamera::CheckViewVolumeXZ: stage prop frustum cull far radius ($f13) & fovPad ($f14)
        // - 0x00250E38 cGround::isClip: terrain edge cosine threshold ($f12) for 16:9 / far draw distance
        // - 0x002501E8 SCENE::calcfog: mild atmospheric fog push-back
        // - 0x001A8C58 cFILTER::main + 0x001AA0F8 cFILTER::blur: suppress PS2 frame ghosting / motion smear cleanly
        PS2Runtime::RecompiledFunction s_origSub1803C0 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub251688 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub10D2D0 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub250E38 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub2501E8 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub1A8C58 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub1AA0F8 = nullptr;
        std::atomic<bool> s_wasMotionBlurDisabled{false};
        std::atomic<bool> s_primeBlurOnce{false};

        void basaraEmMovePrep_0x1803C0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t emCtrl = GPR_U32(ctx, 4);
            if (s_origSub1803C0)
                s_origSub1803C0(rdram, ctx, runtime);
            else
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }

            const float mult = std::clamp(basara::settings::drawDistanceScale(), 1.0f, 1.5f);
            if (mult <= 1.01f || emCtrl == 0u || isBasaraCutsceneActive(rdram))
                return;

            const float origFade = basaraReadFloat(rdram, emCtrl + 0x9010u);
            const float origClip = basaraReadFloat(rdram, emCtrl + 0x9014u);
            if (std::isfinite(origFade) && origFade > 0.0f)
                basaraWriteFloat(rdram, emCtrl + 0x9010u, origFade * mult);
            if (std::isfinite(origClip) && origClip > 0.0f)
                basaraWriteFloat(rdram, emCtrl + 0x9014u, origClip * mult);
        }

        void basaraScrollMove_0x251688(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t scroll = GPR_U32(ctx, 4);
            if (s_origSub251688)
                s_origSub251688(rdram, ctx, runtime);
            else
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }

            const float mult = std::clamp(basara::settings::drawDistanceScale(), 1.0f, 1.5f);
            if (mult <= 1.01f || scroll == 0u || isBasaraCutsceneActive(rdram))
                return;

            const float origFade = basaraReadFloat(rdram, scroll + 0x30u);
            if (std::isfinite(origFade) && origFade > 0.0f)
                basaraWriteFloat(rdram, scroll + 0x30u, origFade * mult);
        }

        void basaraCheckViewVolumeXZ_0x10D2D0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!isBasaraCutsceneActive(rdram))
            {
                const float mult = std::clamp(basara::settings::drawDistanceScale(), 1.0f, 1.5f);
                if (mult > 1.01f)
                    ctx->f[13] *= mult;
                if (mult > 1.01f || basara::settings::isTrueWidescreen3dActive())
                    ctx->f[14] += 15.0f;
            }
            if (s_origSub10D2D0)
                s_origSub10D2D0(rdram, ctx, runtime);
            else
                ctx->pc = GPR_U32(ctx, 31);
        }

        void basaraGroundIsClip_0x250E38(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!isBasaraCutsceneActive(rdram) &&
                (basara::settings::drawDistanceScale() > 1.01f || basara::settings::isTrueWidescreen3dActive()) &&
                ctx->f[12] > 0.50f)
            {
                ctx->f[12] = 0.50f;
            }
            if (s_origSub250E38)
                s_origSub250E38(rdram, ctx, runtime);
            else
                ctx->pc = GPR_U32(ctx, 31);
        }

        void basaraCalcFog_0x2501E8(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t scene = GPR_U32(ctx, 4);
            const float mult = std::clamp(basara::settings::drawDistanceScale(), 1.0f, 1.5f);
            bool patched = false;
            uint32_t camBase = 0u;
            float origNear = 0.0f, origFar = 0.0f;
            if (mult > 1.01f && scene != 0u && !isBasaraCutsceneActive(rdram))
            {
                const uint32_t cam = basaraReadU32(rdram, 0x00305A78u) & 1u;
                camBase = scene + cam * 0x70u;
                origNear = basaraReadFloat(rdram, camBase + 0x13Cu);
                origFar = basaraReadFloat(rdram, camBase + 0x140u);
                if (std::isfinite(origNear) && std::isfinite(origFar) && origFar > origNear && origFar > 0.0f)
                {
                    const float fogScale = 1.0f + (mult - 1.0f) * 0.5f;
                    basaraWriteFloat(rdram, camBase + 0x13Cu, origNear * fogScale);
                    basaraWriteFloat(rdram, camBase + 0x140u, origFar * fogScale);
                    patched = true;
                }
            }
            if (s_origSub2501E8)
                s_origSub2501E8(rdram, ctx, runtime);
            else
                ctx->pc = GPR_U32(ctx, 31);
            if (patched)
            {
                basaraWriteFloat(rdram, camBase + 0x13Cu, origNear);
                basaraWriteFloat(rdram, camBase + 0x140u, origFar);
            }
        }

        void basaraFilterBlur_0x1AA0F8(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (s_primeBlurOnce.exchange(false, std::memory_order_acq_rel))
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            if (s_origSub1AA0F8)
                s_origSub1AA0F8(rdram, ctx, runtime);
            else
                ctx->pc = GPR_U32(ctx, 31);
        }

        void basaraFilterMain_0x1A8C58(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t filterAddr = GPR_U32(ctx, 4);
            const bool disableNow = basara::settings::disableMotionBlur();
            const bool prevDisabled = s_wasMotionBlurDisabled.exchange(disableNow, std::memory_order_acq_rel);
            if (!disableNow && prevDisabled)
                s_primeBlurOnce.store(true, std::memory_order_release);

            uint8_t origBlurAlpha = 0u;
            uint32_t origEffBlurAlpha = 0u;
            bool patched = false;
            if (disableNow && filterAddr != 0u)
            {
                origBlurAlpha = basaraReadU8(rdram, filterAddr + 0x0Bu);
                origEffBlurAlpha = basaraReadU32(rdram, filterAddr + 0x324u);
                if (origBlurAlpha != 0u)
                {
                    basaraWriteU8(rdram, filterAddr + 0x0Bu, 0u);
                    patched = true;
                }
                if (origEffBlurAlpha != 0u)
                {
                    basaraWriteU32(rdram, filterAddr + 0x324u, 0u);
                    patched = true;
                }
            }
            if (s_origSub1A8C58)
                s_origSub1A8C58(rdram, ctx, runtime);
            else
                ctx->pc = GPR_U32(ctx, 31);
            if (patched)
            {
                basaraWriteU8(rdram, filterAddr + 0x0Bu, origBlurAlpha);
                basaraWriteU32(rdram, filterAddr + 0x324u, origEffBlurAlpha);
            }
        }

        // PS2 VU0 hardware R-register 23-bit LFSR helpers (matches EE/VU0 interpreter).
        // PS2Recomp's translateVU_VRNEXT rotates ctx->vu0_r as an integer LFSR without
        // writing the destination VF register or IEEE-754 [1.0f, 2.0f) exponent bits,
        // so sub_00105070 ([-1, +1)) and sub_001050A8 ([0, +1)) consume stale $vf5.x from
        // prior VU0 math and blow up cEFF_ESP particle scales/offsets to 4000+ pixels.
        uint32_t basaraStepVu0R5x(R5900Context *ctx)
        {
            alignas(16) uint32_t rWords[4]{};
            _mm_storeu_si128(reinterpret_cast<__m128i *>(rWords), _mm_castps_si128(ctx->vu0_r));
            uint32_t rreg = rWords[0];
            if ((rreg & 0x007FFFFFu) == 0u)
            {
                rreg = 0x3F800001u;
            }
            for (int step = 0; step < 5; ++step)
            {
                const uint32_t x = (rreg >> 4) & 1u;
                const uint32_t y = (rreg >> 22) & 1u;
                rreg = 0x3F800000u | (((rreg << 1) ^ x ^ y) & 0x007FFFFFu);
            }
            ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(rreg)));
            return rreg;
        }

        void basaraFinishVu0RandReturn(R5900Context *ctx, float val)
        {
            ctx->vu0_vf[5] = _mm_move_ss(ctx->vu0_vf[5], _mm_set_ss(val));
            SET_GPR_VEC(ctx, 2, _mm_castps_si128(ctx->vu0_vf[5]));
            ctx->f[0] = val;
            ctx->pc = GPR_U32(ctx, 31);
        }

        void basaraVu0RandSeed_0x105050(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
        {
            uint32_t bits = 0u;
            std::memcpy(&bits, &ctx->f[12], sizeof(bits));
            SET_GPR_S32(ctx, 8, static_cast<int32_t>(bits));
            ctx->vu0_vf[5] = _mm_castsi128_ps(GPR_VEC(ctx, 8));
            uint32_t mant = bits & 0x007FFFFFu;
            if (mant == 0u)
            {
                mant = (bits != 0u) ? ((bits ^ (bits >> 16)) & 0x007FFFFFu) : 1u;
                if (mant == 0u)
                {
                    mant = 1u;
                }
            }
            const uint32_t rreg = 0x3F800000u | mant;
            ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(rreg)));
            ctx->pc = GPR_U32(ctx, 31);
        }

        void basaraVu0RandSigned_0x105070(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
        {
            const uint32_t rreg = basaraStepVu0R5x(ctx);
            float rf = 1.0f;
            std::memcpy(&rf, &rreg, sizeof(rf));
            ctx->vu0_vf[6] = _mm_move_ss(ctx->vu0_vf[6], _mm_set_ss(2.0f));
            ctx->vu0_vf[7] = _mm_move_ss(ctx->vu0_vf[7], _mm_set_ss(3.0f));
            basaraFinishVu0RandReturn(ctx, (rf * 2.0f) - 3.0f);
        }

        void basaraVu0RandUnit_0x1050A8(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
        {
            const uint32_t rreg = basaraStepVu0R5x(ctx);
            float rf = 1.0f;
            std::memcpy(&rf, &rreg, sizeof(rf));
            ctx->vu0_vf[6] = _mm_move_ss(ctx->vu0_vf[6], _mm_set_ss(1.0f));
            basaraFinishVu0RandReturn(ctx, rf - 1.0f);
        }

        // Defense-in-depth replacement for sub_00109DD0 (0x109DD0..0x109E90):
        // Updates camera occlusion state on up to 10 cached/current mesh pointers while
        // clamping counts <= 10 and validating pointers before writing 0x1BC + camOff.
        void basaraCamOccUpdate_0x109DD0(uint8_t *rdram, R5900Context *ctx, PS2Runtime * /*runtime*/)
        {
            constexpr int32_t kMaxOccEntries = 10;
            const uint32_t camAddr = GPR_U32(ctx, 4);
            if (camAddr == 0u)
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }

            const uint32_t camOff = basaraReadU32(rdram, camAddr + 0xDA0u) << 1u;
            int32_t prevCount = static_cast<int32_t>(basaraReadU32(rdram, camAddr + 0x920u));
            int32_t currCount = static_cast<int32_t>(basaraReadU32(rdram, camAddr + 0x8F4u));
            if (prevCount > kMaxOccEntries || currCount > kMaxOccEntries)
            {
                static std::atomic<uint32_t> s_occClampLogs{0u};
                if (s_occClampLogs.fetch_add(1u, std::memory_order_relaxed) < 8u)
                {
                    std::fprintf(stderr,
                                 "[basara-occ-guard] clamped occlusion count prev=%d curr=%d cam=0x%08x\n",
                                 prevCount, currCount, camAddr);
                }
                if (prevCount > kMaxOccEntries)
                {
                    prevCount = kMaxOccEntries;
                }
                if (currCount > kMaxOccEntries)
                {
                    currCount = kMaxOccEntries;
                    basaraWriteU32(rdram, camAddr + 0x8F4u, static_cast<uint32_t>(currCount));
                }
            }

            const auto writeOccFlag = [&](uint32_t objPtr, uint16_t flag)
            {
                if (objPtr < 0x00100000u || objPtr >= PS2_RAM_SIZE || camOff >= 0x10000u)
                {
                    return;
                }
                const uint32_t target = objPtr + camOff + 0x1BCu;
                if ((target & 1u) != 0u || target + sizeof(uint16_t) > PS2_RAM_SIZE)
                {
                    return;
                }
                basaraWriteU16(rdram, target, flag);
            };

            for (int32_t i = 0; i < prevCount; ++i)
            {
                const uint32_t objPtr = basaraReadU32(rdram, camAddr + 0x924u + static_cast<uint32_t>(i) * 4u);
                writeOccFlag(objPtr, 3u);
            }
            for (int32_t i = 0; i < currCount; ++i)
            {
                const uint32_t objPtr = basaraReadU32(rdram, camAddr + 0x8F8u + static_cast<uint32_t>(i) * 4u);
                writeOccFlag(objPtr, 2u);
            }

            basaraWriteU32(rdram, camAddr + 0x920u, static_cast<uint32_t>(currCount));
            for (int32_t i = 0; i < kMaxOccEntries; ++i)
            {
                const uint32_t word = basaraReadU32(rdram, camAddr + 0x8F8u + static_cast<uint32_t>(i) * 4u);
                basaraWriteU32(rdram, camAddr + 0x924u + static_cast<uint32_t>(i) * 4u, word);
            }
            ctx->pc = GPR_U32(ctx, 31);
        }

        bool isAsyncAdxfEnabled() noexcept
        {
            static const bool s_enabled = []()
            {
                const char *e = std::getenv("BASARA_ASYNC_ADXF");
                return !(e && e[0] == '0');
            }();
            return s_enabled;
        }

        struct PendingAdxfJob
        {
            uint32_t fdSlot = 0u;
            std::filesystem::path hostPath;
            uint64_t offsetBytes = 0u;
            uint32_t destAddr = 0u;
            uint32_t bytesToRead = 0u;
            uint32_t reqBytes = 0u;
            uint32_t curProgress = 0u;
            uint32_t sectorsToRead = 0u;
            std::vector<uint8_t> staging;
            std::atomic<bool> done{false};
            bool ok = true;
            uint64_t lastPollVsync = 0u;
            uint32_t sameTickPolls = 0u;
            std::condition_variable cv;
        };

        class AdxfAsyncManager
        {
        public:
            static AdxfAsyncManager &instance()
            {
                static AdxfAsyncManager s_inst;
                return s_inst;
            }

            ~AdxfAsyncManager()
            {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_stop = true;
                }
                m_cv.notify_all();
                if (m_worker.joinable())
                {
                    m_worker.join();
                }
            }

            void enqueue(const std::shared_ptr<PendingAdxfJob> &job)
            {
                std::call_once(m_once, [this]()
                {
                    m_worker = std::thread([this]()
                    {
                        ThreadNaming::SetCurrentThreadName("BasaraAdxfWorker");
                        for (;;)
                        {
                            std::shared_ptr<PendingAdxfJob> cur;
                            {
                                std::unique_lock<std::mutex> lock(m_mutex);
                                m_cv.wait(lock, [this]()
                                {
                                    return m_stop || !m_queue.empty();
                                });
                                if (m_stop && m_queue.empty())
                                {
                                    break;
                                }
                                cur = std::move(m_queue.front());
                                m_queue.pop_front();
                            }
                            if (cur)
                            {
                                if (cur->bytesToRead > 0u)
                                {
                                    cur->staging.resize(cur->bytesToRead);
                                    cur->ok = ps2x::io_cache::readHostRangeCached(
                                        cur->hostPath,
                                        cur->offsetBytes,
                                        cur->staging.data(),
                                        cur->bytesToRead,
                                        nullptr);
                                }
                                {
                                    std::lock_guard<std::mutex> lock(m_mutex);
                                    cur->done.store(true, std::memory_order_release);
                                }
                                cur->cv.notify_all();
                            }
                        }
                    });
                });

                std::shared_ptr<PendingAdxfJob> previous;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    auto it = m_jobs.find(job->fdSlot);
                    if (it != m_jobs.end())
                    {
                        previous = it->second;
                        m_jobs.erase(it);
                    }
                }
                if (previous)
                {
                    std::unique_lock<std::mutex> lock(m_mutex);
                    previous->cv.wait(lock, [&previous]()
                    {
                        return previous->done.load(std::memory_order_acquire);
                    });
                }

                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_jobs[job->fdSlot] = job;
                    m_queue.push_back(job);
                }
                m_cv.notify_one();
            }

            // Returns: -1 = no pending async job for fdSlot, 2 = ADXF_STAT_READING, 3 = ADXF_STAT_READEND (committed).
            int pollJob(uint32_t fdSlot, uint8_t *rdram, PS2Runtime *runtime, uint64_t curVsync, bool allowSpinWait)
            {
                std::shared_ptr<PendingAdxfJob> job;
                uint32_t waitedEeCycles = 0u;
                {
                    std::unique_lock<std::mutex> lock(m_mutex);
                    auto it = m_jobs.find(fdSlot);
                    if (it == m_jobs.end())
                    {
                        return -1;
                    }
                    job = it->second;
                    if (!job->done.load(std::memory_order_acquire))
                    {
                        if (allowSpinWait)
                        {
                            if (curVsync == job->lastPollVsync)
                            {
                                ++job->sameTickPolls;
                            }
                            else
                            {
                                job->lastPollVsync = curVsync;
                                job->sameTickPolls = 1u;
                            }
                            if (job->sameTickPolls > 32u)
                            {
                                const auto waitStart = std::chrono::steady_clock::now();
                                job->cv.wait_for(lock, std::chrono::milliseconds(1), [&job]()
                                {
                                    return job->done.load(std::memory_order_acquire);
                                });
                                const auto waitedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - waitStart).count();
                                if (waitedUs > 0)
                                {
                                    const uint64_t clampedUs = std::min<uint64_t>(static_cast<uint64_t>(waitedUs), 4000ull);
                                    waitedEeCycles = static_cast<uint32_t>(
                                        (clampedUs * EeScheduler::kEeClockHz) / 1000000ull);
                                }
                            }
                        }
                        if (!job->done.load(std::memory_order_acquire))
                        {
                            lock.unlock();
                            if (runtime != nullptr && waitedEeCycles > 0u)
                            {
                                runtime->eeScheduler().accountCycles(waitedEeCycles);
                            }
                            return 2;
                        }
                    }
                    m_jobs.erase(it);
                }

                if (runtime != nullptr && waitedEeCycles > 0u)
                {
                    runtime->eeScheduler().accountCycles(waitedEeCycles);
                }
                commitJob(rdram, *job);
                return 3;
            }

            bool cancelJob(uint32_t fdSlot)
            {
                std::shared_ptr<PendingAdxfJob> job;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    auto it = m_jobs.find(fdSlot);
                    if (it == m_jobs.end())
                    {
                        return false;
                    }
                    job = std::move(it->second);
                    m_jobs.erase(it);
                }
                if (job)
                {
                    std::unique_lock<std::mutex> lock(m_mutex);
                    job->cv.wait(lock, [&job]()
                    {
                        return job->done.load(std::memory_order_acquire);
                    });
                }
                return true;
            }

        private:
            AdxfAsyncManager() = default;

            static void commitJob(uint8_t *rdram, const PendingAdxfJob &job)
            {
                if (job.bytesToRead > 0u && !job.staging.empty())
                {
                    (void)basaraWriteBytes(rdram, job.destAddr, job.staging.data(), job.bytesToRead);
                }
                if (job.reqBytes > job.bytesToRead)
                {
                    const uint32_t tailLen = job.reqBytes - job.bytesToRead;
                    const uint32_t tailAddr = job.destAddr + job.bytesToRead;
                    if (uint8_t *tailPtr = getMemPtr(rdram, tailAddr))
                    {
                        if (getMemPtr(rdram, tailAddr + tailLen - 1u) != nullptr)
                        {
                            std::memset(tailPtr, 0, tailLen);
                        }
                        else
                        {
                            std::vector<uint8_t> zeros(tailLen, 0u);
                            (void)basaraWriteBytes(rdram, tailAddr, zeros.data(), tailLen);
                        }
                    }
                }
                basaraWriteU32(rdram, job.fdSlot + 16u, job.curProgress + job.sectorsToRead);
                basaraWriteU32(rdram, job.fdSlot + 8u, 0u);
                basaraWriteU8(rdram, job.fdSlot + 1u, 3u); // ADXF_STAT_READEND
                basaraWriteU8(rdram, job.fdSlot + 2u, 0u);
            }

            std::once_flag m_once;
            std::mutex m_mutex;
            std::condition_variable m_cv;
            std::deque<std::shared_ptr<PendingAdxfJob>> m_queue;
            std::unordered_map<uint32_t, std::shared_ptr<PendingAdxfJob>> m_jobs;
            std::thread m_worker;
            bool m_stop = false;
        };

        PS2Runtime::RecompiledFunction s_origSub293438 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub293AF0 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub293808 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub293710 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub29A998 = nullptr;

        void basaraAdxfReadNw_0x293438(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t fdSlot = GPR_U32(ctx, 4);
            const uint32_t reqSectors = GPR_U32(ctx, 5);
            const uint32_t destAddr = GPR_U32(ctx, 6);
            const uint32_t metaPtr = fdSlot ? basaraReadU32(rdram, fdSlot + 20u) : 0u;
            std::filesystem::path hostPath;
            uint32_t hostSize = 0u;

            if (!isAsyncAdxfEnabled() || fdSlot == 0u || metaPtr == 0u ||
                !ps2_stubs::ps2HostCdResolveGuestPath(rdram, metaPtr + 16u, hostPath, hostSize))
            {
                if (s_origSub293438)
                {
                    ctx->pc = 0x00293438u;
                    s_origSub293438(rdram, ctx, runtime);
                }
                return;
            }

            const uint32_t curProgress = basaraReadU32(rdram, fdSlot + 16u);
            const uint32_t totalSectors = basaraReadU32(rdram, fdSlot + 12u);
            const uint32_t startSector = basaraReadU32(rdram, fdSlot + 44u);
            const uint32_t exactSize = basaraReadU32(rdram, fdSlot + 24u);
            const uint32_t remSectors = (totalSectors > curProgress) ? (totalSectors - curProgress) : 0u;
            const uint32_t sectorsToRead = std::min(reqSectors, remSectors);
            const uint32_t reqBytes = sectorsToRead * 2048u;
            const uint32_t alreadyBytes = curProgress * 2048u;
            const uint32_t remExact = (exactSize > alreadyBytes) ? (exactSize - alreadyBytes) : 0u;
            const uint32_t bytesToRead = std::min(reqBytes, remExact);
            const uint64_t offsetBytes = static_cast<uint64_t>(startSector + curProgress) * 2048ull;

            bool completedNow = (bytesToRead == 0u);
            if (!completedNow)
            {
                if (uint8_t *dstPtr = getMemPtr(rdram, destAddr))
                {
                    if (getMemPtr(rdram, destAddr + bytesToRead - 1u) != nullptr)
                    {
                        completedNow = ps2x::io_cache::tryReadCachedRange(hostPath, offsetBytes, dstPtr, bytesToRead);
                    }
                }
            }

            if (completedNow)
            {
                if (curProgress == 0u)
                {
                    uint32_t clipFid = 0u, clipSz = 0u;
                    if (ps2x::io_cache::findAfsSubfileByOffset(hostPath, offsetBytes, clipFid, clipSz))
                        basara::subtitles::notifyClipPlayed(hostPath, clipFid, clipSz);
                }
                (void)AdxfAsyncManager::instance().cancelJob(fdSlot);
                if (reqBytes > bytesToRead)
                {
                    if (uint8_t *tail = getMemPtr(rdram, destAddr + bytesToRead))
                    {
                        std::memset(tail, 0, reqBytes - bytesToRead);
                    }
                }
                basaraWriteU32(rdram, fdSlot + 16u, curProgress + sectorsToRead);
                basaraWriteU32(rdram, fdSlot + 8u, 0u);
                basaraWriteU8(rdram, fdSlot + 1u, 3u); // ADXF_STAT_READEND
                basaraWriteU8(rdram, fdSlot + 2u, 0u);
                SET_GPR_S32(ctx, 2, static_cast<int32_t>(sectorsToRead));
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }

            auto job = std::make_shared<PendingAdxfJob>();
            job->fdSlot = fdSlot;
            job->hostPath = std::move(hostPath);
            job->offsetBytes = offsetBytes;
            job->destAddr = destAddr;
            job->bytesToRead = bytesToRead;
            job->reqBytes = reqBytes;
            job->curProgress = curProgress;
            job->sectorsToRead = sectorsToRead;
            job->lastPollVsync = runtime ? runtime->eeScheduler().currentVSyncTick() : 0u;
            if (curProgress == 0u)
            {
                uint32_t clipFid = 0u, clipSz = 0u;
                if (ps2x::io_cache::findAfsSubfileByOffset(job->hostPath, job->offsetBytes, clipFid, clipSz))
                    basara::subtitles::notifyClipPlayed(job->hostPath, clipFid, clipSz);
            }
            AdxfAsyncManager::instance().enqueue(job);

            basaraWriteU32(rdram, fdSlot + 8u, 0u);
            basaraWriteU8(rdram, fdSlot + 1u, 2u); // ADXF_STAT_READING
            basaraWriteU8(rdram, fdSlot + 2u, 0u);
            SET_GPR_S32(ctx, 2, static_cast<int32_t>(sectorsToRead));
            ctx->pc = GPR_U32(ctx, 31);
        }

        void basaraAdxfGetStat_0x293AF0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t fdSlot = GPR_U32(ctx, 4);
            if (isAsyncAdxfEnabled() && fdSlot != 0u && fdSlot != 0xDEADBEEFu)
            {
                const uint64_t vt = runtime ? runtime->eeScheduler().currentVSyncTick() : 0u;
                const int stat = AdxfAsyncManager::instance().pollJob(fdSlot, rdram, runtime, vt, true);
                if (stat >= 0)
                {
                    SET_GPR_S32(ctx, 2, stat);
                    ctx->pc = GPR_U32(ctx, 31);
                    return;
                }
            }
            if (s_origSub293AF0)
            {
                ctx->pc = 0x00293AF0u;
                s_origSub293AF0(rdram, ctx, runtime);
            }
        }

        void basaraAdxfExecOne_0x293808(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t fdSlot = GPR_U32(ctx, 4);
            if (isAsyncAdxfEnabled() && fdSlot != 0u)
            {
                const uint64_t vt = runtime ? runtime->eeScheduler().currentVSyncTick() : 0u;
                if (AdxfAsyncManager::instance().pollJob(fdSlot, rdram, runtime, vt, false) >= 0)
                {
                    ctx->pc = GPR_U32(ctx, 31);
                    return;
                }
            }
            if (s_origSub293808)
            {
                ctx->pc = 0x00293808u;
                s_origSub293808(rdram, ctx, runtime);
            }
        }

        void basaraAdxfStop_0x293710(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t fdSlot = GPR_U32(ctx, 4);
            if (isAsyncAdxfEnabled() && fdSlot != 0u && AdxfAsyncManager::instance().cancelJob(fdSlot))
            {
                basaraWriteU8(rdram, fdSlot + 1u, 1u); // ADXF_STAT_STOP
                SET_GPR_S32(ctx, 2, 3);
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            if (s_origSub293710)
            {
                ctx->pc = 0x00293710u;
                s_origSub293710(rdram, ctx, runtime);
            }
        }

        inline bool resolveAfsSubfileByPatId(const uint8_t *rdram,
                                             uint32_t patid,
                                             uint32_t fid,
                                             std::filesystem::path &hostPathOut,
                                             uint64_t &subOffOut,
                                             uint32_t &subSizeOut)
        {
            if (patid >= 256u)
                return false;
            const uint32_t metaPtr = basaraReadU32(rdram, 0x0033C460u + (patid << 2u));
            if (metaPtr == 0u)
                return false;
            uint32_t hostSize = 0u;
            if (!ps2_stubs::ps2HostCdResolveGuestPath(rdram, metaPtr + 16u, hostPathOut, hostSize))
                return false;
            return ps2x::io_cache::getAfsSubfileRange(hostPathOut, fid, subOffOut, subSizeOut);
        }

        void basaraAdxtStartAfs_0x29A998(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t patid = GPR_U32(ctx, 5);
            const uint32_t fid = GPR_U32(ctx, 6);
            if (isAsyncAdxfEnabled())
            {
                std::filesystem::path hostPath;
                uint64_t subOff = 0u;
                uint32_t subSize = 0u;
                if (resolveAfsSubfileByPatId(rdram, patid, fid, hostPath, subOff, subSize))
                {
                    basara::subtitles::notifyClipPlayed(hostPath, fid, subSize);
                    ps2x::io_cache::enqueuePrefetchRange(
                        hostPath,
                        subOff,
                        std::min<size_t>(subSize, 524288u));
                }
            }
            if (s_origSub29A998)
            {
                ctx->pc = 0x0029A998u;
                s_origSub29A998(rdram, ctx, runtime);
            }
        }

        PS2Runtime::RecompiledFunction s_origSub2B5FF0 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub2B7C00 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub2B4108 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub1C9200 = nullptr;

        inline void dispatchMovieStartAfs(uint8_t *rdram,
                                          R5900Context *ctx,
                                          PS2Runtime *runtime,
                                          uint32_t pc,
                                          PS2Runtime::RecompiledFunction origFn)
        {
            const uint32_t patid = GPR_U32(ctx, 5);
            const uint32_t fid = GPR_U32(ctx, 6);
            std::filesystem::path hostPath;
            uint64_t subOff = 0u;
            uint32_t subSize = 0u;
            if (resolveAfsSubfileByPatId(rdram, patid, fid, hostPath, subOff, subSize))
            {
                basara::subtitles::notifyMovieStarted(hostPath, fid, subSize);
                if (isAsyncAdxfEnabled())
                {
                    ps2x::io_cache::enqueuePrefetchRange(
                        hostPath,
                        subOff,
                        std::min<size_t>(subSize, 1048576u));
                }
            }
            if (origFn)
            {
                ctx->pc = pc;
                origFn(rdram, ctx, runtime);
            }
        }

        void basaraMwPlyStartAfs_0x2B5FF0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            dispatchMovieStartAfs(rdram, ctx, runtime, 0x002B5FF0u, s_origSub2B5FF0);
        }

        void basaraMwPlyStartAfsLp_0x2B7C00(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            dispatchMovieStartAfs(rdram, ctx, runtime, 0x002B7C00u, s_origSub2B7C00);
        }

        void basaraMwPlyGetFrm_0x2B4108(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t frmInfoPtr = GPR_U32(ctx, 5);
            if (s_origSub2B4108)
            {
                ctx->pc = 0x002B4108u;
                s_origSub2B4108(rdram, ctx, runtime);
            }
            if (frmInfoPtr != 0u)
            {
                const uint32_t bufAddr = basaraReadU32(rdram, frmInfoPtr + 0x00u);
                const uint32_t frameNo = basaraReadU32(rdram, frmInfoPtr + 0x24u);
                basara::subtitles::updateMovieFrame(frameNo, bufAddr);
            }
        }

        void basaraStopMovie_0x1C9200(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            basara::subtitles::notifyMovieStopped();
            if (s_origSub1C9200)
            {
                ctx->pc = 0x001C9200u;
                s_origSub1C9200(rdram, ctx, runtime);
            }
        }

        PS2Runtime::RecompiledFunction s_origSub1CA718 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub1CB288 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub1C03B0 = nullptr;
        PS2Runtime::RecompiledFunction s_origSub1C0578 = nullptr;

        thread_local int t_drawMsgDepth = 0;

        struct ScopedCounterGuard
        {
            int &counter;
            explicit ScopedCounterGuard(int &c) noexcept : counter(c) { ++counter; }
            ~ScopedCounterGuard() { --counter; }
        };

        inline uint8_t *getWritableGuestPtr(uint8_t *rdram, uint32_t vaddr, uint32_t sizeBytes) noexcept
        {
            if (!rdram || vaddr == 0u)
                return nullptr;
            uint32_t off = 0u;
            bool scratch = false;
            if (!ps2ResolveGuestPointer(vaddr, off, scratch))
                return nullptr;
            const uint32_t limit = scratch ? PS2_SCRATCHPAD_SIZE : PS2_RAM_SIZE;
            if (static_cast<uint64_t>(off) + sizeBytes > static_cast<uint64_t>(limit))
                return nullptr;
            return getMemPtr(rdram, vaddr);
        }

        uint32_t emitDirectGsSentinel(uint8_t *rdram,
                                      R5900Context *ctx,
                                      PS2Runtime *runtime,
                                      const basara::text_bridge::DrawTextCmd &cmd,
                                      uint32_t bridgeSeq)
        {
            if (!s_origSub1C03B0 || bridgeSeq == 0u)
                return 0u;
            const uint8_t *g2dPtr = getWritableGuestPtr(rdram, 0x0030ED24u, 4u);
            if (!g2dPtr)
                return 0u;
            uint32_t g2dSys = 0u;
            std::memcpy(&g2dSys, g2dPtr, sizeof(g2dSys));
            if (g2dSys == 0u)
                return 0u;

            const uint32_t origPc = ctx->pc;
            const uint32_t origSp = GPR_U32(ctx, 29);
            const uint32_t origRa = GPR_U32(ctx, 31);
            uint64_t savedArgs[8]{};
            for (int r = 4; r <= 11; ++r)
                savedArgs[r - 4] = GPR_U64(ctx, r);

            const uint32_t childSp = (origSp & ~0xFu) - 0x50u;
            const uint32_t uvAddr = childSp + 0x10u;
            const uint32_t quadAddr = childSp + 0x20u;
            const uint32_t rgbaAddr = childSp + 0x30u;
            uint8_t *uvPtr = getWritableGuestPtr(rdram, uvAddr, 16u);
            uint8_t *quadPtr = getWritableGuestPtr(rdram, quadAddr, 16u);
            uint8_t *rgbaPtr = getWritableGuestPtr(rdram, rgbaAddr, 16u);
            if (!uvPtr || !quadPtr || !rgbaPtr)
                return 0u;

            const float zeroUv[4]{0.0f, 0.0f, 0.0f, 0.0f};
            const float zeroQuad[4]{
                std::clamp(cmd.ps2X, 16.0f, 496.0f),
                std::clamp(cmd.ps2Y, 16.0f, 432.0f),
                0.0f,
                0.0f
            };
            float encRgba[4]{};
            basara::text_bridge::encodeMarkerRgba(bridgeSeq, encRgba);
            std::memcpy(uvPtr, zeroUv, sizeof(zeroUv));
            std::memcpy(quadPtr, zeroQuad, sizeof(zeroQuad));
            std::memcpy(rgbaPtr, encRgba, sizeof(encRgba));

            uint32_t priority = 0u;
            const uint32_t mgrAddr = static_cast<uint32_t>(savedArgs[1] & 0xFFFFFFFFu);
            if (const uint8_t *priPtr = getWritableGuestPtr(rdram, mgrAddr + 0x190u, 4u))
                std::memcpy(&priority, priPtr, sizeof(priority));
            if (priority >= 8u)
                priority = 7u;
            SET_GPR_U32(ctx, 29, childSp);
            SET_GPR_S32(ctx, 4, static_cast<int32_t>(g2dSys));
            SET_GPR_S32(ctx, 5, static_cast<int32_t>(quadAddr));
            SET_GPR_S32(ctx, 6, static_cast<int32_t>(uvAddr));
            SET_GPR_S32(ctx, 7, static_cast<int32_t>(rgbaAddr));
            SET_GPR_S32(ctx, 8, static_cast<int32_t>(priority));
            SET_GPR_S32(ctx, 9, 0);
            SET_GPR_S32(ctx, 10, static_cast<int32_t>(savedArgs[7] & 0xFFFFFFFFu));
            SET_GPR_S32(ctx, 11, 0);

            ctx->pc = 0x001C03B0u;
            s_origSub1C03B0(rdram, ctx, runtime);
            const uint32_t itemAddr = GPR_U32(ctx, 2);

            uint32_t okAddr = 0u;
            if (itemAddr != 0u)
            {
                if (uint8_t *itemPtr = getWritableGuestPtr(rdram, itemAddr, 0x220u))
                {
                    // Force 0x1BD4C8 -> 0x1BA498 (untextured quad) so 0x1BBDB8 cannot overwrite RGB to 128.0f.
                    const uint32_t zero = 0u;
                    const uint16_t useRawD0 = 0xFFFFu;
                    std::memcpy(itemPtr + 0x1D0u, &zero, sizeof(zero));
                    std::memcpy(itemPtr + 0x1D4u, &zero, sizeof(zero));
                    std::memcpy(itemPtr + 0x1FEu, &useRawD0, sizeof(useRawD0));
                    std::memcpy(itemPtr + 0xD0u, encRgba, sizeof(encRgba));
                    std::memcpy(itemPtr + 0x110u, encRgba, sizeof(encRgba));
                    okAddr = itemAddr;
                }
            }

            SET_GPR_U32(ctx, 29, origSp);
            SET_GPR_U32(ctx, 31, origRa);
            for (int r = 4; r <= 11; ++r)
                SET_GPR_U64(ctx, r, savedArgs[r - 4]);
            ctx->pc = origPc;
            return okAddr;
        }

        void basaraDrawSprite_0x1C03B0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (s_origSub1C03B0)
            {
                ctx->pc = 0x001C03B0u;
                s_origSub1C03B0(rdram, ctx, runtime);
            }
        }

        void basaraDrawQuad_0x1C0578(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (s_origSub1C0578)
            {
                ctx->pc = 0x001C0578u;
                s_origSub1C0578(rdram, ctx, runtime);
            }
        }

        void basaraLoadMsgPack_0x1CA718(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t mgrAddr = GPR_U32(ctx, 4);
            const uint32_t fid = GPR_U32(ctx, 5);
            if (s_origSub1CA718)
            {
                ctx->pc = 0x001CA718u;
                s_origSub1CA718(rdram, ctx, runtime);
            }
            basara::localizer::noteLoadMsgPack(rdram, mgrAddr, fid);
        }

        void basaraDrawMsg_0x1CB288(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const bool topLevel = (t_drawMsgDepth == 0);
            ScopedCounterGuard depthGuard(t_drawMsgDepth);
            basara::localizer::PreparedDraw prep;
            bool handled = false;
            if (topLevel && basara::settings::textLanguage() != 0)
            {
                handled = basara::localizer::prepareLocalizedDraw(rdram, ctx, prep);
            }
            if (handled)
            {
                const bool useGsSentinel = (basara::settings::pcsx2GsMode() == 0) &&
                                           basara::text_bridge::isGsRendererReady() &&
                                           s_origSub1C03B0 != nullptr;
                const uint32_t itemAddr = (useGsSentinel && prep.bridgeSeq != 0u)
                                              ? emitDirectGsSentinel(rdram, ctx, runtime, prep.cmd, prep.bridgeSeq)
                                              : 0u;
                const bool emitted = (itemAddr != 0u);
                if (!emitted)
                    basara::text_overlay::pushBridgeCmd(prep.cmd);
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            if (prep.suppressOriginal)
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            if (s_origSub1CB288)
            {
                ctx->pc = 0x001CB288u;
                s_origSub1CB288(rdram, ctx, runtime);
            }
        }

        // Exact native R5900 implementations of the 9 hot vtable sub-entry functions in SLPM_668.48
        // that are not emitted as standalone entries in register_functions.cpp.
        // Replaces parent-function aliasing (which caused 0x1BD198 cIdPoly4F::Trans to fall through into
        // 0x1BD158 ~cIdPoly4F and crash Free Battle cBriefing Equipment Select at 0x1BEB08 -> 0x0)
        // while still eliminating ~93% of steady-state software interpreter trips.

        // 0x00119990: cEffect conditional flag toggle on *(u16*)(a0 + 0xFC) (bits 0x2 and 0x4).
        void basaraHot_0x119990(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t a0 = GPR_U32(ctx, 4);
            const uint32_t a1 = GPR_U32(ctx, 5) & 0xFFu;
            const uint32_t a2 = GPR_U32(ctx, 6);
            const uint32_t a3 = GPR_U32(ctx, 7);
            const uint32_t t0 = GPR_U32(ctx, 8);
            const uint32_t t1 = GPR_U32(ctx, 9);
            const uint32_t t2 = GPR_U32(ctx, 10);

            if (basaraReadU16(rdram, a0 + 0xCAu) != a2 && a2 != 0xFFFFFFFFu)
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            if (basaraReadU32(rdram, a0 + 0xF8u) != a3 && a3 != 0xFFFFFFFFu)
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            if (basaraReadU32(rdram, a0 + 0x114u) != t1 && t1 != 0u)
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            if (basaraReadU32(rdram, a0 + 0x11Cu) != t0 && t0 != 0u)
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }

            uint16_t flags = basaraReadU16(rdram, a0 + 0xFCu);
            if (a1 == 0u)
            {
                if (t2 == 1u)
                    flags &= 0xFFFDu;
                flags &= 0xFFFBu;
            }
            else
            {
                if (t2 == 1u)
                    flags |= 0x0002u;
                flags |= 0x0004u;
            }
            basaraWriteU16(rdram, a0 + 0xFCu, flags);
            ctx->pc = GPR_U32(ctx, 31);
        }

        // 0x0011B440: cEffect per-frame particle step (frame counter, velocity damping, VU0 VMUL color/scale, alpha hold).
        void basaraHot_0x11B440(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t a1 = GPR_U32(ctx, 4);

            if (basaraReadU8(rdram, a1 + 0xDDu) == 0u)
            {
                const uint8_t prevDc = basaraReadU8(rdram, a1 + 0xDCu);
                const uint32_t pD8 = basaraReadU32(rdram, a1 + 0xD8u);
                const uint8_t nextDc = static_cast<uint8_t>(prevDc + 1u);
                basaraWriteU8(rdram, a1 + 0xDCu, nextDc);

                const uint32_t obj = basaraReadU32(rdram, pD8);
                const uint8_t limit = basaraReadU8(rdram, obj + 3u);
                if (nextDc >= limit)
                {
                    const uint16_t objFlags = basaraReadU16(rdram, obj);
                    if ((objFlags & 1u) != 0u)
                    {
                        basaraWriteU8(rdram, a1 + 0xDCu, 0u);
                    }
                    else if ((objFlags & 2u) != 0u)
                    {
                        basaraWriteU8(rdram, a1 + 0xDCu, prevDc);
                        basaraWriteU16(rdram, a1 + 0xFCu, static_cast<uint16_t>(basaraReadU16(rdram, a1 + 0xFCu) & 0xFFF7u));
                    }
                    else
                    {
                        basaraWriteU8(rdram, a1 + 0xDCu, prevDc);
                        basaraWriteU16(rdram, a1 + 0xFCu, static_cast<uint16_t>((basaraReadU16(rdram, a1 + 0xFCu) | 0x0010u) & 0xFFFBu));
                    }
                }
                basaraWriteU8(rdram, a1 + 0xDDu, basaraReadU8(rdram, a1 + 0xDEu));
            }

            const uint8_t cnt190 = basaraReadU8(rdram, a1 + 0x190u);
            if (cnt190 != 0u)
            {
                basaraWriteU8(rdram, a1 + 0x190u, static_cast<uint8_t>(cnt190 - 1u));
            }
            else
            {
                const float f2 = basaraReadFloat(rdram, a1 + 0x178u);
                const float f3 = basaraReadFloat(rdram, a1 + 0x17Cu);
                const float f4 = basaraReadFloat(rdram, a1 + 0x180u);
                const float f6 = ps2_fadd(f2, f3);
                const float f5 = ps2_fadd(f2, f4);
                basaraWriteFloat(rdram, a1 + 0x188u, ps2_fadd(basaraReadFloat(rdram, a1 + 0x188u), f6));
                basaraWriteFloat(rdram, a1 + 0x18Cu, ps2_fadd(basaraReadFloat(rdram, a1 + 0x18Cu), f5));

                const uint32_t p10c = basaraReadU32(rdram, a1 + 0x10Cu);
                const float damp = basaraReadFloat(rdram, p10c + 0x5Cu);
                basaraWriteFloat(rdram, a1 + 0x178u, ps2_fmul(f2, damp));
                basaraWriteFloat(rdram, a1 + 0x17Cu, ps2_fmul(f3, damp));
                basaraWriteFloat(rdram, a1 + 0x180u, ps2_fmul(f4, damp));
            }

            // lqc2 vf20, 0x60(a1); lqc2 vf21, 0x70(a1); vmul.xyzw vf20, vf20, vf21; sqc2 vf20, 0x60(a1)
            const uint32_t addr60 = (a1 + 0x60u) & ~0xFu;
            const uint32_t addr70 = (a1 + 0x70u) & ~0xFu;
            float vecC[4]{};
            float vecM[4]{};
            (void)basaraReadBytes(rdram, addr60, vecC, sizeof(vecC));
            (void)basaraReadBytes(rdram, addr70, vecM, sizeof(vecM));
            for (int i = 0; i < 4; ++i)
                vecC[i] = basaraVuFix(vecC[i] * vecM[i]);
            (void)basaraWriteBytes(rdram, addr60, vecC, sizeof(vecC));

            if (basaraFloatLe(basaraReadFloat(rdram, a1 + 0x6Cu), 1.0f))
                basaraWriteU16(rdram, a1 + 0xFCu, static_cast<uint16_t>(basaraReadU16(rdram, a1 + 0xFCu) | 0x0010u));

            const int8_t b111 = static_cast<int8_t>(basaraReadU8(rdram, a1 + 0x111u));
            if (b111 > 0)
            {
                basaraWriteFloat(rdram, a1 + 0x7Cu, 1.0f);
                basaraWriteFloat(rdram, a1 + 0x6Cu, ps2_fmul(basaraReadFloat(rdram, a1 + 0x6Cu), 0.99f));
            }
            else
            {
                const uint8_t v1 = basaraReadU8(rdram, a1 + 0x108u);
                if (v1 != 0u)
                {
                    const uint16_t flagsE0 = basaraReadU16(rdram, a1 + 0xE0u);
                    if ((flagsE0 & 2u) == 0u)
                    {
                        const float f0 = basaraReadFloat(rdram, a1 + 0x6Cu);
                        const float f1 = basaraReadFloat(rdram, a1 + 0xE4u);
                        if (basaraFloatLe(f1, f0))
                        {
                            basaraWriteFloat(rdram, a1 + 0x6Cu, f1);
                            basaraWriteFloat(rdram, a1 + 0x7Cu, 1.0f);
                            basaraWriteU16(rdram, a1 + 0xE0u, static_cast<uint16_t>(flagsE0 | 2u));
                        }
                    }
                    else
                    {
                        const uint8_t dec = static_cast<uint8_t>(v1 - 1u);
                        basaraWriteU8(rdram, a1 + 0x108u, dec);
                        if (dec == 0u)
                            basaraWriteFloat(rdram, a1 + 0x7Cu, basaraReadFloat(rdram, a1 + 0xE8u));
                    }
                }
            }

            basaraWriteU8(rdram, a1 + 0xDDu, static_cast<uint8_t>(basaraReadU8(rdram, a1 + 0xDDu) - 1u));
            ctx->pc = GPR_U32(ctx, 31);
        }

        // 0x001BD198 (cIdPoly4F::Trans) and 0x001BDBA0 (cIdPoly4S::Trans):
        // Unwind-safe native implementations with exact 128-byte stack layout and switch(ctx->pc) resume labels.
        template <bool IsPoly4S>
        void basaraHot_cIdPoly4Trans(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            constexpr uint32_t kEntryPc = IsPoly4S ? 0x001BDBA0u : 0x001BD198u;
            constexpr uint32_t kCall1Pc = IsPoly4S ? 0x001BDC38u : 0x001BD22Cu;
            constexpr uint32_t kRet1Pc = IsPoly4S ? 0x001BDC40u : 0x001BD234u;
            constexpr uint32_t kCall2aPc = IsPoly4S ? 0x001BDC5Cu : 0x001BD250u;
            constexpr uint32_t kRet2aPc = IsPoly4S ? 0x001BDC64u : 0x001BD258u;
            constexpr uint32_t kCall2bPc = IsPoly4S ? 0x001BDC6Cu : 0x001BD260u;
            constexpr uint32_t kRet2Pc = IsPoly4S ? 0x001BDC74u : 0x001BD268u;
            constexpr uint32_t kCall3Pc = IsPoly4S ? 0x001BDC74u : 0x001BD268u;
            constexpr uint32_t kRet3Pc = IsPoly4S ? 0x001BDC7Cu : 0x001BD270u;
            constexpr uint32_t kCall4Pc = IsPoly4S ? 0x001BDC84u : 0x001BD278u;
            constexpr uint32_t kRet4Pc = IsPoly4S ? 0x001BDC8Cu : 0x001BD280u;

            switch (ctx->pc)
            {
            case kEntryPc:
                goto label_entry;
            case kRet1Pc:
                goto label_ret1;
            case kRet2aPc:
                goto label_ret2;
            case kRet2Pc:
                goto label_ret2;
            case kRet3Pc:
                goto label_ret3;
            case kRet4Pc:
                goto label_epilogue;
            default:
                break;
            }

        label_entry:
            {
                const uint32_t curPtr = basaraReadU32(rdram, 0x00581A78u);
                const uint32_t basePtr = basaraReadU32(rdram, 0x00581A7Cu);
                const uint32_t capBytes = basaraReadU32(rdram, 0x00581A80u);
                const uint32_t availQwc = (capBytes - (curPtr - basePtr)) >> 4u;

                const uint32_t sp = ADD32(GPR_U32(ctx, 29), static_cast<uint32_t>(-128));
                SET_GPR_S32(ctx, 29, static_cast<int32_t>(sp));
                WRITE128(ADD32(sp, 112u) & ~0xFu, GPR_VEC(ctx, 16));
                basaraWriteU64(rdram, sp + 96u, GPR_U64(ctx, 31));
                SET_GPR_U64(ctx, 16, GPR_U64(ctx, 4));

                basaraWriteU32(rdram, sp + 0u, 0u);
                basaraWriteU8(rdram, sp + 4u, 4u);
                basaraWriteU8(rdram, sp + 5u, 15u);
                basaraWriteU8(rdram, sp + 6u, 5u);
                basaraWriteU8(rdram, sp + 7u, 2u);
                basaraWriteU8(rdram, sp + 8u, 0u);
                basaraWriteU8(rdram, sp + 9u, IsPoly4S ? 1u : 0u);
                basaraWriteU8(rdram, sp + 10u, 0u);
                basaraWriteU8(rdram, sp + 11u, 0u);
                basaraWriteU8(rdram, sp + 12u, 0u);
                basaraWriteU8(rdram, sp + 13u, 255u);
                basaraWriteU32(rdram, sp + 16u, 0xFFFFFFFFu);
                basaraWriteU64(rdram, sp + 24u, 65ull);

                if (availQwc <= 15u)
                    goto label_epilogue;

                SET_GPR_U32(ctx, 31, kRet1Pc);
                SET_GPR_U64(ctx, 4, GPR_U64(ctx, 16));
                ctx->pc = 0x00244CC8u;
                if (!runtime->dispatchGuestBranch(rdram, ctx, 0x00244CC8u, kCall1Pc, kRet1Pc,
                                                  PS2Runtime::GuestBranchKind::DirectCall, "JAL"))
                {
                    return;
                }
                ctx->pc = kRet1Pc;
            }

        label_ret1:
            {
                const uint32_t obj = GPR_U32(ctx, 16);
                SET_GPR_U64(ctx, 4, GPR_U64(ctx, 16));
                if (basaraReadU32(rdram, obj + 0x1D0u) != 0u || basaraReadU32(rdram, obj + 0x1D4u) != 0u)
                {
                    SET_GPR_U64(ctx, 5, GPR_U64(ctx, 29));
                    SET_GPR_U64(ctx, 6, 0ull);
                    SET_GPR_U32(ctx, 31, kRet2aPc);
                    ctx->pc = 0x001BBDB8u;
                    if (!runtime->dispatchGuestBranch(rdram, ctx, 0x001BBDB8u, kCall2aPc, kRet2aPc,
                                                      PS2Runtime::GuestBranchKind::DirectCall, "JAL"))
                    {
                        return;
                    }
                    ctx->pc = kRet2Pc;
                }
                else
                {
                    SET_GPR_U64(ctx, 5, GPR_U64(ctx, 29));
                    SET_GPR_U32(ctx, 31, kRet2Pc);
                    ctx->pc = 0x001BA498u;
                    if (!runtime->dispatchGuestBranch(rdram, ctx, 0x001BA498u, kCall2bPc, kRet2Pc,
                                                      PS2Runtime::GuestBranchKind::DirectCall, "JAL"))
                    {
                        return;
                    }
                    ctx->pc = kRet2Pc;
                }
            }

        label_ret2:
            {
                SET_GPR_U64(ctx, 4, GPR_U64(ctx, 16));
                SET_GPR_U32(ctx, 31, kRet3Pc);
                ctx->pc = 0x00244D08u;
                if (!runtime->dispatchGuestBranch(rdram, ctx, 0x00244D08u, kCall3Pc, kRet3Pc,
                                                  PS2Runtime::GuestBranchKind::DirectCall, "JAL"))
                {
                    return;
                }
                ctx->pc = kRet3Pc;
            }

        label_ret3:
            {
                const uint32_t obj = GPR_U32(ctx, 16);
                SET_GPR_U64(ctx, 4, GPR_U64(ctx, 16));
                SET_GPR_S32(ctx, 5, static_cast<int32_t>(basaraReadU32(rdram, obj + 0x1C0u)));
                SET_GPR_S32(ctx, 6, static_cast<int32_t>(basaraReadU32(rdram, obj + 0x168u)));
                SET_GPR_U32(ctx, 31, kRet4Pc);
                ctx->pc = 0x002450E8u;
                if (!runtime->dispatchGuestBranch(rdram, ctx, 0x002450E8u, kCall4Pc, kRet4Pc,
                                                  PS2Runtime::GuestBranchKind::DirectCall, "JAL"))
                {
                    return;
                }
                ctx->pc = kRet4Pc;
            }

        label_epilogue:
            {
                const uint32_t sp = GPR_U32(ctx, 29);
                SET_GPR_U64(ctx, 2, 0ull);
                SET_GPR_VEC(ctx, 16, READ128(ADD32(sp, 112u) & ~0xFu));
                SET_GPR_U64(ctx, 31, basaraReadU64(rdram, sp + 96u));
                SET_GPR_S32(ctx, 29, static_cast<int32_t>(ADD32(sp, 128u)));
                ctx->pc = GPR_U32(ctx, 31);
            }
        }

        // 0x00214010: Updates sprite/draw priority fields (+0x1F0, +0x1F2) from global table state.
        void basaraHot_0x214010(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t a1 = GPR_U32(ctx, 4);
            const uint32_t idx = basaraReadU32(rdram, 0x00305A78u);
            const int8_t flag = static_cast<int8_t>(basaraReadU8(rdram, a1 + (idx << 1u) + 0x1BCu));
            if (flag != 0)
            {
                basaraWriteU16(rdram, a1 + 0x1F0u, 0u);
                basaraWriteU16(rdram, a1 + 0x1F2u, 7u);
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }

            const uint16_t mode = basaraReadU16(rdram, a1 + 0x282u);
            if (mode == 1u)
            {
                const uint16_t base = basaraReadU16(rdram, a1 + 0x284u);
                const uint16_t g = basaraReadU16(rdram, 0x0030EE70u);
                basaraWriteU16(rdram, a1 + 0x1F0u, static_cast<uint16_t>(base + g));
            }
            else if (mode == 0u)
            {
                const uint16_t g = basaraReadU16(rdram, 0x0030EE70u);
                basaraWriteU16(rdram, a1 + 0x1F0u, static_cast<uint16_t>(g + 2u));
            }
            else if (mode == 2u)
            {
                const uint16_t base = basaraReadU16(rdram, a1 + 0x284u);
                basaraWriteU16(rdram, a1 + 0x1F2u, 5u);
                basaraWriteU16(rdram, a1 + 0x1F0u, base);
            }
            ctx->pc = GPR_U32(ctx, 31);
        }

        // 0x002140B0: UV scroll accumulator wrapping [-1.0f, 1.0f] back to 0.0f.
        void basaraHot_0x2140B0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t a0 = GPR_U32(ctx, 4);
            const float u = ps2_fadd(basaraReadFloat(rdram, a0 + 0x2A0u), basaraReadFloat(rdram, a0 + 0x2A8u));
            const float v = ps2_fadd(basaraReadFloat(rdram, a0 + 0x2A4u), basaraReadFloat(rdram, a0 + 0x2ACu));
            basaraWriteFloat(rdram, a0 + 0x2A0u, u);
            basaraWriteFloat(rdram, a0 + 0x2A4u, v);

            if (basaraFloatLe(1.0f, u) || basaraFloatLe(u, -1.0f))
                basaraWriteU32(rdram, a0 + 0x2A0u, 0u);
            if (basaraFloatLe(1.0f, v) || basaraFloatLe(v, -1.0f))
                basaraWriteU32(rdram, a0 + 0x2A4u, 0u);

            ctx->pc = GPR_U32(ctx, 31);
        }

        // 0x0023D690: Writes a 1-qword GIF A+D register packet at a1 and returns a1 + 32.
        void basaraHot_0x23D690(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t a0 = GPR_U32(ctx, 4);
            const uint32_t a1 = GPR_U32(ctx, 5);
            basaraWriteU64(rdram, a1 + 0u, 0x1000000000008001ull);
            basaraWriteU64(rdram, a1 + 8u, 0x0Eull);
            basaraWriteU64(rdram, a1 + 16u, basaraReadU64(rdram, a0 + 8u));
            basaraWriteU64(rdram, a1 + 24u, static_cast<uint64_t>(basaraReadU8(rdram, a0 + 4u)));
            SET_GPR_S32(ctx, 2, static_cast<int32_t>(ADD32(a1, 32u)));
            ctx->pc = GPR_U32(ctx, 31);
        }

        // 0x003023C0 & 0x003023F0: Traverses linked list nodes via next pointer at +0x184.
        void basaraHot_0x3023C0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t a0 = GPR_U32(ctx, 4);
            const uint32_t a1 = GPR_U32(ctx, 5);
            uint32_t node = basaraReadU32(rdram, a0 + 0x184u);
            for (uint32_t i = 0u; i < a1; ++i)
                node = basaraReadU32(rdram, node + 0x184u);
            SET_GPR_S32(ctx, 2, static_cast<int32_t>(node));
            ctx->pc = GPR_U32(ctx, 31);
        }

        // Sengoku Basara 2: Heroes (SLPM_668.48, NTSC-J) HLE bindings from SNR2 export symbol table.
        // Replaces libpad 3020 guest wrappers with host DualShock 2 stubs (ps2xIOP has no SIO2 hardware),
        // plus PS2-conformant & stack-bounds-safe grid raycast helpers (0x1007D8 / 0x100BC8),
        // the 16:9 Hor+ frustum/projection fix (0x10D570), and the VU0 R-register RNG fix (0x105050/70/A8).
        void applyBasara2Overrides(PS2Runtime &runtime)
        {
            bindAddressHandler(runtime, 0x0028f8d0u, "scePadInit");
            bindAddressHandler(runtime, 0x0028fc80u, "scePadPortOpen");
            bindAddressHandler(runtime, 0x0028ffc0u, "scePadRead");
            bindAddressHandler(runtime, 0x00290038u, "scePadGetState");
            bindAddressHandler(runtime, 0x00290170u, "scePadGetReqState");
            bindAddressHandler(runtime, 0x002901d8u, "scePadInfoMode");
            bindAddressHandler(runtime, 0x00290310u, "scePadSetMainMode");
            bindAddressHandler(runtime, 0x002903c8u, "scePadSetActDirect");
            bindAddressHandler(runtime, 0x00290490u, "scePadSetActAlign");
            bindAddressHandler(runtime, 0x00290618u, "scePadInfoPressMode");
            bindAddressHandler(runtime, 0x00290698u, "scePadEnterPressMode");
            bindAddressHandler(runtime, 0x002913A0u, "sceCdLayerSearchFile");
            runtime.replaceFunction(0x001007D8u, &basaraSegmentIntersectsEdge_0x1007D8);
            runtime.replaceFunction(0x00100BC8u, &basaraRayWalkCells_0x100BC8);
            const bool hooked109DD0 = runtime.replaceFunction(0x00109DD0u, &basaraCamOccUpdate_0x109DD0);
            const bool hooked105050 = runtime.replaceFunction(0x00105050u, &basaraVu0RandSeed_0x105050);
            const bool hooked105070 = runtime.replaceFunction(0x00105070u, &basaraVu0RandSigned_0x105070);
            const bool hooked1050A8 = runtime.replaceFunction(0x001050A8u, &basaraVu0RandUnit_0x1050A8);

            constexpr uint32_t kSub10D570 = 0x0010D570u;
            bool hooked10D570 = false;
            if (g_ps2RecompiledFunctionTableSlotCount > 0u &&
                kSub10D570 >= g_ps2RecompiledFunctionTableBase &&
                kSub10D570 < g_ps2RecompiledFunctionTableEnd)
            {
                const uint32_t slot = (kSub10D570 - g_ps2RecompiledFunctionTableBase) >> 2u;
                if (slot < g_ps2RecompiledFunctionTableSlotCount && g_ps2RecompiledFunctionTable[slot] != nullptr)
                {
                    s_origSub10D570 = g_ps2RecompiledFunctionTable[slot];
                    hooked10D570 = runtime.replaceFunction(kSub10D570, &basaraProjMatrix_0x10D570);
                }
            }

            const int hookedRandCount = (hooked105050 ? 1 : 0) + (hooked105070 ? 1 : 0) + (hooked1050A8 ? 1 : 0);

            // Exact native implementations for all 9 hot vtable sub-entries that ps2_recomp does not
            // emit as standalone entries in register_functions.cpp. Avoids parent-function aliasing
            // (which broke Free Battle cBriefing Equipment Select) while eliminating ~93% of
            // steady-state fallback interpreter trips on Basara 2.
            int hookedAotMissing = 0;
            if (runtime.replaceFunction(0x00119990u, &basaraHot_0x119990)) ++hookedAotMissing;
            if (runtime.replaceFunction(0x0011B440u, &basaraHot_0x11B440)) ++hookedAotMissing;
            {
                constexpr uint32_t kPoly4FAddrs[6] = {
                    0x001BD198u, 0x001BD234u, 0x001BD258u, 0x001BD268u, 0x001BD270u, 0x001BD280u};
                bool ok = true;
                for (uint32_t addr : kPoly4FAddrs)
                    ok = runtime.registerFunction(addr, &basaraHot_cIdPoly4Trans<false>) && ok;
                if (ok) ++hookedAotMissing;
            }
            {
                constexpr uint32_t kPoly4SAddrs[6] = {
                    0x001BDBA0u, 0x001BDC40u, 0x001BDC64u, 0x001BDC74u, 0x001BDC7Cu, 0x001BDC8Cu};
                bool ok = true;
                for (uint32_t addr : kPoly4SAddrs)
                    ok = runtime.registerFunction(addr, &basaraHot_cIdPoly4Trans<true>) && ok;
                if (ok) ++hookedAotMissing;
            }
            if (runtime.replaceFunction(0x00214010u, &basaraHot_0x214010)) ++hookedAotMissing;
            if (runtime.replaceFunction(0x002140B0u, &basaraHot_0x2140B0)) ++hookedAotMissing;
            if (runtime.replaceFunction(0x0023D690u, &basaraHot_0x23D690)) ++hookedAotMissing;
            if (runtime.replaceFunction(0x003023C0u, &basaraHot_0x3023C0)) ++hookedAotMissing;
            if (runtime.replaceFunction(0x003023F0u, &basaraHot_0x3023C0)) ++hookedAotMissing;

            auto lookupOrigFn = [](uint32_t pc) -> PS2Runtime::RecompiledFunction
            {
                if (g_ps2RecompiledFunctionTableSlotCount > 0u &&
                    pc >= g_ps2RecompiledFunctionTableBase &&
                    pc < g_ps2RecompiledFunctionTableEnd)
                {
                    const uint32_t slot = (pc - g_ps2RecompiledFunctionTableBase) >> 2u;
                    if (slot < g_ps2RecompiledFunctionTableSlotCount)
                    {
                        return g_ps2RecompiledFunctionTable[slot];
                    }
                }
                return nullptr;
            };
            s_origSub293438 = lookupOrigFn(0x00293438u);
            s_origSub293AF0 = lookupOrigFn(0x00293AF0u);
            s_origSub293808 = lookupOrigFn(0x00293808u);
            s_origSub293710 = lookupOrigFn(0x00293710u);
            s_origSub29A998 = lookupOrigFn(0x0029A998u);
            int hookedAdxfAsync = 0;
            if (runtime.registerFunction(0x00293438u, &basaraAdxfReadNw_0x293438)) ++hookedAdxfAsync;
            if (runtime.registerFunction(0x00293AF0u, &basaraAdxfGetStat_0x293AF0)) ++hookedAdxfAsync;
            if (runtime.registerFunction(0x00293808u, &basaraAdxfExecOne_0x293808)) ++hookedAdxfAsync;
            if (runtime.registerFunction(0x00293710u, &basaraAdxfStop_0x293710)) ++hookedAdxfAsync;
            if (runtime.registerFunction(0x0029A998u, &basaraAdxtStartAfs_0x29A998)) ++hookedAdxfAsync;

            int hookedVisual = 0;
            auto hookVisual = [&](uint32_t pc, PS2Runtime::RecompiledFunction &origOut, PS2Runtime::RecompiledFunction replacement)
            {
                origOut = lookupOrigFn(pc);
                if (origOut && runtime.replaceFunction(pc, replacement))
                    ++hookedVisual;
            };
            hookVisual(0x001803C0u, s_origSub1803C0, &basaraEmMovePrep_0x1803C0);
            hookVisual(0x00251688u, s_origSub251688, &basaraScrollMove_0x251688);
            hookVisual(0x0010D2D0u, s_origSub10D2D0, &basaraCheckViewVolumeXZ_0x10D2D0);
            hookVisual(0x00250E38u, s_origSub250E38, &basaraGroundIsClip_0x250E38);
            hookVisual(0x002501E8u, s_origSub2501E8, &basaraCalcFog_0x2501E8);
            hookVisual(0x001A8C58u, s_origSub1A8C58, &basaraFilterMain_0x1A8C58);
            hookVisual(0x001AA0F8u, s_origSub1AA0F8, &basaraFilterBlur_0x1AA0F8);

            int hookedText = 0;
            auto hookText = [&](uint32_t pc, PS2Runtime::RecompiledFunction &origOut, PS2Runtime::RecompiledFunction replacement)
            {
                origOut = lookupOrigFn(pc);
                if (origOut && runtime.replaceFunction(pc, replacement))
                    ++hookedText;
            };
            hookText(0x001CA718u, s_origSub1CA718, &basaraLoadMsgPack_0x1CA718);
            hookText(0x001CB288u, s_origSub1CB288, &basaraDrawMsg_0x1CB288);
            hookText(0x001C03B0u, s_origSub1C03B0, &basaraDrawSprite_0x1C03B0);
            hookText(0x001C0578u, s_origSub1C0578, &basaraDrawQuad_0x1C0578);
            basara::localizer::preloadAsync();

            int hookedMovie = 0;
            auto hookMovie = [&](uint32_t pc, PS2Runtime::RecompiledFunction &origOut, PS2Runtime::RecompiledFunction replacement)
            {
                origOut = lookupOrigFn(pc);
                if (origOut && runtime.replaceFunction(pc, replacement))
                    ++hookedMovie;
            };
            hookMovie(0x002B5FF0u, s_origSub2B5FF0, &basaraMwPlyStartAfs_0x2B5FF0);
            hookMovie(0x002B7C00u, s_origSub2B7C00, &basaraMwPlyStartAfsLp_0x2B7C00);
            hookMovie(0x002B4108u, s_origSub2B4108, &basaraMwPlyGetFrm_0x2B4108);
            hookMovie(0x001C9200u, s_origSub1C9200, &basaraStopMovie_0x1C9200);

            std::cerr << "[game_overrides] SLPM_668.48: bound " << (14 + (hooked109DD0 ? 1 : 0) + (hooked10D570 ? 1 : 0) + hookedRandCount + hookedAotMissing + hookedAdxfAsync + hookedVisual + hookedText + hookedMovie)
                      << " HLE overrides (11 scePad* + sceCdLayerSearchFile + 2 stage raycast guards"
                      << (hooked109DD0 ? " + 0x109DD0 cam occ guard" : "")
                      << (hooked10D570 ? " + 0x10D570 widescreen render fix" : "")
                      << (hookedRandCount == 3 ? " + 0x105050/70/A8 VU0 VRNEXT RNG fix" : "")
                      << " + " << hookedAotMissing << "/9 hot AOT sub-entries"
                      << " + " << hookedAdxfAsync << "/5 async CRI ADXF/ADXT prefetch hooks"
                      << " + " << hookedVisual << "/7 draw distance & cFILTER visual hooks"
                      << " + " << hookedText << "/4 text localizer hooks"
                      << " + " << hookedMovie << "/4 SFD movie subtitle hooks)"
                      << std::endl;
        }

        const AutoRegister g_basara2Overrides{Descriptor{
            "Sengoku Basara 2 (SLPM_668.48)",
            "SLPM_668.48",
            0x00100008u,
            0u,
            &applyBasara2Overrides}};
    }
}
