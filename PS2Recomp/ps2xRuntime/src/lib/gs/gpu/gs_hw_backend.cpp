// GOW-Port: render-target GS renderer, see include/runtime/gs/gs_hw_backend.h.
#include "runtime/gs/gs_hw_backend.h"
#include "gs_texture_store.h"
#include "runtime/gs/gs_swizzle.h"
#include "gs_gl.h"
#include "runtime/gs/gs_frame_latency.h"
#include "runtime/gs/gs_shader_cache.h"
#include "../gs_gpu_helpers.h"
#include "runtime/gs/gs_shared_present.h"
#include "runtime/basara_settings.h"
#include "runtime/basara_remaster_r3.h"
#include "runtime/basara_replay_recorder.h"
#include "runtime/gs/gs_dump.h"

#if defined(__has_include)
#if __has_include(<libavcodec/avcodec.h>) && __has_include(<libavformat/avformat.h>) && __has_include(<libswscale/swscale.h>)
#define BASARA_REPLAY_HAS_FFMPEG 1
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}
#endif
#endif
#include "runtime/bug_catcher.h"
#define PS2_GS_TEX_REPL_IMPL
#include "runtime/gs/gs_texture_replacements.h"
#include "runtime/basara_text_gl_atlas.h"

#include <map>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <unordered_set>

extern std::atomic<uint64_t> g_profGsUploadUs;
extern std::atomic<uint64_t> g_profGsDrawUs;

#ifdef _WIN32
extern "C" __declspec(dllimport) int __stdcall GetSystemMetrics(int nIndex);
#endif

namespace
{
    std::atomic<const char *> g_gsHwLastOp{"idle"};

    struct GsOpScope
    {
        const char *prev;
        explicit GsOpScope(const char *op) noexcept
            : prev(g_gsHwLastOp.exchange(op, std::memory_order_relaxed)) {}
        ~GsOpScope() noexcept
        {
            g_gsHwLastOp.store(prev, std::memory_order_relaxed);
        }
    };

    inline bool isGsPerfEnabled() noexcept
    {
        static const bool s_enabled = []()
        {
            const char *env = std::getenv("BASARA_PERF");
            return env != nullptr && env[0] != '\0' && env[0] != '0';
        }();
        return s_enabled;
    }

    struct GsProfScope
    {
        std::atomic<uint64_t> &accum;
        std::chrono::steady_clock::time_point start;
        bool active;
        explicit GsProfScope(std::atomic<uint64_t> &target)
            : accum(target), active(isGsPerfEnabled())
        {
            if (active)
            {
                start = std::chrono::steady_clock::now();
            }
        }
        ~GsProfScope()
        {
            if (!active)
            {
                return;
            }
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - start)
                                .count();
            if (us > 0)
            {
                accum.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
            }
        }
    };
}
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    using namespace GSGL;

    constexpr GLenum kArrayBuffer = 0x8892;
    constexpr GLenum kFloat = 0x1406;
    constexpr GLenum kColorAttachment0 = 0x8CE0;
    constexpr GLenum kDepthAttachment = 0x8D00;
    constexpr GLenum kReadFramebuffer = 0x8CA8;
    constexpr GLenum kDrawFramebuffer = 0x8CA9;
    constexpr GLenum kFramebufferComplete = 0x8CD5;
    constexpr GLenum kDepthComponent32F = 0x8CAC;
    constexpr GLenum kDepthComponent = 0x1902;
    constexpr GLenum kBlend = 0x0BE2;
    constexpr GLenum kDepthTest = 0x0B71;
    constexpr GLenum kScissorTest = 0x0C11;
    constexpr GLenum kCullFace = 0x0B44;
    constexpr GLenum kPolygonOffsetFill = 0x8037;
    constexpr GLenum kOne = 1, kZero = 0;
    constexpr GLenum kSrc1Alpha = 0x8589, kOneMinusSrc1Alpha = 0x88FB;
    constexpr GLenum kDstColor = 0x0306;
    constexpr GLenum kConstantColor = 0x8001, kOneMinusConstantColor = 0x8002;
    constexpr GLenum kFuncAdd = 0x8006, kFuncSubtract = 0x800A, kFuncReverseSubtract = 0x800B;
    constexpr GLbitfield kColorBufferBit = 0x4000, kDepthBufferBit = 0x100;
    constexpr GLenum kNever = 0x200, kLess = 0x201, kLEqual = 0x203, kGreater = 0x204, kGEqual = 0x206, kAlways = 0x207;
    constexpr GLenum kTexture0 = 0x84C0;
    constexpr GLint kRepeat = 0x2901;
    constexpr GLenum kUnpackAlignment = 0x0CF5, kPackAlignment = 0x0D05;
    constexpr GLenum kFalse = 0, kTrue = 1;
    constexpr GLenum kMaxTextureSize = 0x0D33;
    constexpr GLenum kRgba16F = 0x881A;
    constexpr GLenum kHalfFloat = 0x140B;
    constexpr GLenum kR8 = 0x8229;
    constexpr GLenum kRed = 0x1903;

    const char *kVsSource = R"(#version 330 core
layout(location = 0) in vec2 aPos;     // PS2 pixels, centre-adjusted
layout(location = 1) in float aZ;      // 0..1
layout(location = 2) in vec4 aCol;     // 0..255
layout(location = 3) in vec3 aSTQ;
layout(location = 4) in vec2 aUV;      // texels
layout(location = 5) in vec4 aUVClamp; // texels: the range the GS samples (sprites), else unbounded
uniform vec2 uInvSize;
noperspective out vec4 vCol;
flat out vec4 vColFlat;
noperspective out vec3 vSTQ;
noperspective out vec2 vUV;
flat out vec4 vUVClamp;
void main()
{
    gl_Position = vec4(aPos * uInvSize * 2.0 - 1.0, aZ * 2.0 - 1.0, 1.0);
    vCol = aCol;
    vColFlat = aCol;
    vSTQ = aSTQ;
    vUV = aUV;
    vUVClamp = aUVClamp;
}
)";

    const char *kFsSource = R"(#version 330 core
noperspective in vec4 vCol;
flat in vec4 vColFlat;
noperspective in vec3 vSTQ;
noperspective in vec2 vUV;
flat in vec4 vUVClamp;
layout(location = 0, index = 0) out vec4 oColor;
layout(location = 0, index = 1) out vec4 oBlend;
uniform sampler2D uTex;
uniform vec2 uTexSize;   // size the sampled image is normalised by (render targets: their own size)
uniform vec2 uTexDim;    // TEX0 TW/TH: size STQ coordinates are scaled by

// Reinterpreting fetch: the texture lives in the memory a render target was drawn into, but with another format / width /
// layout (16 bit view of a 32 bit target, T8H = alpha plane, other pitch...). The texel's GS memory address is computed
// from the texture format, mapped back to the render-target pixel that owns it and the bits are re-extracted: pure address
// math on the GPU, no memory image.
uniform int uReinterp;
uniform int uDate, uDatm;   // destination alpha test (reads the target itself)
// GS blend done in the shader (reads the target): destination-alpha factor (Ad, 0x80 = 1.0) and COLCLAMP=0 wrap-around,
// which fixed-function blending cannot express. uAbcd = ALPHA A, B, C, D selectors.
uniform int uSwBlend, uColClamp, uPabe, uFba;
uniform ivec4 uAbcd;
uniform float uFix;
// Z buffer in the colour memory of the target itself (ZBP == FBP): the test reads the Z word from the target's colour,
// a passing write stores the Z word there. 0 = off, else 1 + ZTST.
uniform int uZAlias, uZAliasWrite;
uniform float uZAliasMax;
uniform sampler2D uDest;
uniform int uZTex;     // 16/24/32: sampling a depth buffer (Z16/Z24/Z32 texture)
uniform float uZMax;
)";

    // Shared by the draw shader and the CLUT fetch: a texel of a texture format read from a render target's memory.
    const char *kReinterpretSource = R"(
uniform usampler2D uTables;
uniform sampler2D uRtColor;
uniform sampler2D uPalette;
uniform ivec4 uTexFmt;   // pageShiftX, pageShiftY, pixelsPerPageShift, unpackedShift
uniform ivec4 uTexFmt2;  // bitOffset, texelBits, tableOffset, kind (0 CT32, 1 CT24, 2 CT16, 3 indexed)
uniform ivec4 uRtFmt;    // pageShiftX, pageShiftY, pixelsPerPageShift, bits per pixel
uniform ivec4 uRtFmt2;   // inverseTableOffset, fbp (pages), fbw (64 px), 0
uniform ivec4 uTex0;     // tbp, tbw, width, height
uniform vec2 uRtPx;      // render target size in PS2 pixels

uint tab(uint i) { return texelFetch(uTables, ivec2(int(i & 2047u), int(i >> 11)), 0).r; }

vec4 reinterpretTexel(ivec2 p)
{
    uint x = uint(p.x), y = uint(p.y);
    uint psx = uint(uTexFmt.x), psy = uint(uTexFmt.y);
    uint effBw = max(uint(uTex0.y), 1u);
    uint effBase = uint(uTex0.x) + (y >> psy) * ((effBw * 64u * 32u) >> psx);
    uint page = (effBase >> 5) + (x >> psx);
    uint entry = ((effBase & 31u) << (psx + psy)) + ((y & ((1u << psy) - 1u)) << psx) + (x & ((1u << psx) - 1u));
    uint pixelIndex = (page << uint(uTexFmt.z)) + tab(uint(uTexFmt2.z) + entry);
    uint bitpos = (pixelIndex << uint(uTexFmt.w)) + uint(uTexFmt2.x);
    uint B = uint(uRtFmt.w);
    uint rtIdx = bitpos / B;
    uint within = bitpos % B;
    uint rtBase = uint(uRtFmt2.y) << uint(uRtFmt.z);
    if (rtIdx < rtBase) return vec4(1.0, 0.0, 1.0, 1.0);
    uint rel = rtIdx - rtBase;
    uint rpage = rel >> uint(uRtFmt.z);
    uint inpage = rel & ((1u << uint(uRtFmt.z)) - 1u);
    uint e = tab(uint(uRtFmt2.x) + inpage);
    uint rpsx = uint(uRtFmt.x), rpsy = uint(uRtFmt.y);
    uint fbw = uint(uRtFmt2.z);
    uint px = (rpage % fbw) * (1u << rpsx) + (e & ((1u << rpsx) - 1u));
    uint py = (rpage / fbw) * (1u << rpsy) + (e >> rpsx);
    ivec2 rtHostSize = textureSize(uRtColor, 0);
    ivec2 rtSample = clamp(ivec2(floor((vec2(float(px), float(py)) + 0.5) * vec2(rtHostSize) / uRtPx)), ivec2(0), rtHostSize - ivec2(1));
    vec4 c = texelFetch(uRtColor, rtSample, 0) * 255.0;
    c = floor(c + 0.5);
    uint word;
    if (B == 32u)
        word = uint(c.r) | (uint(c.g) << 8) | (uint(c.b) << 16) | (uint(c.a) << 24);
    else
        word = (c.a >= 128.0 ? 0x8000u : 0u) | ((uint(c.b) >> 3) << 10) | ((uint(c.g) >> 3) << 5) | (uint(c.r) >> 3);
    uint bits = uint(uTexFmt2.y);
    uint value = (bits >= 32u) ? (word >> within) : ((word >> within) & ((1u << bits) - 1u));
    int kind = uTexFmt2.w;
    if (kind == 0) return vec4(float(value & 255u), float((value >> 8) & 255u), float((value >> 16) & 255u), float((value >> 24) & 255u)) / 255.0;
    if (kind == 1) return vec4(float(value & 255u), float((value >> 8) & 255u), float((value >> 16) & 255u), 128.0) / 255.0; // alpha via uRtTex24 path
    if (kind == 2)
    {
        vec3 rgb = vec3(float(value & 31u), float((value >> 5) & 31u), float((value >> 10) & 31u)) * 8.0;
        return vec4(rgb, ((value & 0x8000u) != 0u) ? 128.0 : 0.0) / 255.0;
    }
    return texelFetch(uPalette, ivec2(int(value & 255u), 0), 0);
}
)";

    const char *kFsTail = R"(
// Paletted textures (T8/T4 and their H variants): uTex holds the indices (R8, cached per VRAM upload), the colour comes
// from uIdxPalette (256x1, cached per CLUT); filtering is done on the looked-up colours like the GS.
uniform int uIndexed, uLinear, uAniso, uSpriteUpscale;
uniform ivec4 uWrap; // per axis (x, y): 0 repeat, 1 clamp
uniform sampler2D uIdxPalette;
ivec2 wrapTexelCoord(ivec2 p, ivec2 size)
{
    p.x = (uWrap.x == 0) ? ((p.x % size.x) + size.x) % size.x : clamp(p.x, 0, size.x - 1);
    p.y = (uWrap.y == 0) ? ((p.y % size.y) + size.y) % size.y : clamp(p.y, 0, size.y - 1);
    return p;
}
vec4 indexedTexel(ivec2 p)
{
    ivec2 size = max(ivec2(uTexDim), ivec2(1));
    p = wrapTexelCoord(p, size);
    int idx = int(texelFetch(uTex, p, 0).r * 255.0 + 0.5);
    return texelFetch(uIdxPalette, ivec2(idx, 0), 0);
}
uniform int uTme, uFst, uTfx, uTcc, uIip;
uniform int uRtTex24; // sampling a render target as PSMCT24 (1) or PSMCT16 (2): alpha comes from TEXA
uniform float uTa0;
uniform float uTa1;
uniform int uAem;
uniform int uAte, uAtst, uAref;
uniform int uFailTint; // debug: GOW_GS_HW_FAILTINT paints alpha-test failing fragments magenta
uniform int uPass; // 0 = no alpha test, 1 = keep passing fragments, 2 = keep failing fragments
uniform float uBlendScale; // 1/128 style: alpha factor = min(a * scale, 1)
uniform float uRtHalfOffset; // upscaled RT linear bloom half-pixel alignment offset (PS2 texels)

vec4 fetchSpriteColor(ivec2 p)
{
    if (uIndexed != 0)
        return indexedTexel(p);
    ivec2 size = max(textureSize(uTex, 0), ivec2(1));
    return texelFetch(uTex, wrapTexelCoord(p, size), 0);
}
float xbrColorDist(vec4 a, vec4 b)
{
    vec3 d = abs(a.rgb - b.rgb);
    float y = 0.299 * d.r + 0.587 * d.g + 0.114 * d.b;
    float u = abs(dot(a.rgb - b.rgb, vec3(-0.14713, -0.28886, 0.436)));
    float v = abs(dot(a.rgb - b.rgb, vec3(0.615, -0.51499, -0.10001)));
    return 4.0 * y + u + v + 6.0 * abs(a.a - b.a);
}
vec4 sampleSuperXbr(vec2 sampleUv)
{
    vec2 fcoord = sampleUv - 0.5;
    ivec2 p0 = ivec2(floor(fcoord));
    vec2 fp = fcoord - vec2(p0);
    // 4x4 neighborhood centered on (p0, p0+1)
    vec4 E  = fetchSpriteColor(p0);
    vec4 F  = fetchSpriteColor(p0 + ivec2(1, 0));
    vec4 H  = fetchSpriteColor(p0 + ivec2(0, 1));
    vec4 I  = fetchSpriteColor(p0 + ivec2(1, 1));
    vec4 B  = fetchSpriteColor(p0 + ivec2(0, -1));
    vec4 C  = fetchSpriteColor(p0 + ivec2(1, -1));
    vec4 D  = fetchSpriteColor(p0 + ivec2(-1, 0));
    vec4 G  = fetchSpriteColor(p0 + ivec2(-1, 1));
    vec4 A  = fetchSpriteColor(p0 + ivec2(-1, -1));
    vec4 F4 = fetchSpriteColor(p0 + ivec2(2, 0));
    vec4 I4 = fetchSpriteColor(p0 + ivec2(2, 1));
    vec4 H5 = fetchSpriteColor(p0 + ivec2(0, 2));
    vec4 I5 = fetchSpriteColor(p0 + ivec2(1, 2));
    vec4 C1 = fetchSpriteColor(p0 + ivec2(2, -1));
    vec4 G5 = fetchSpriteColor(p0 + ivec2(-1, 2));
    vec4 I9 = fetchSpriteColor(p0 + ivec2(2, 2));

    // Edge strength along main diagonal (E-I) vs anti-diagonal (F-H)
    float dEI = xbrColorDist(E, I) + xbrColorDist(A, E) + xbrColorDist(I, I9) + 0.5 * (xbrColorDist(D, H) + xbrColorDist(B, F) + xbrColorDist(F, I4) + xbrColorDist(H, I5));
    float dFH = xbrColorDist(F, H) + xbrColorDist(C, F) + xbrColorDist(H, G5) + 0.5 * (xbrColorDist(B, D) + xbrColorDist(E, C1) + xbrColorDist(D, G) + xbrColorDist(F4, I));

    // Local 2x2 alpha-aware bilinear fallback & smoothstep edge sharpen
    vec2 w = fp;
    float bias = (dFH - dEI) * 1.35;
    float edgeMag = clamp(abs(dFH - dEI) * 2.5, 0.0, 1.0);
    vec2 sw = mix(w, smoothstep(0.0, 1.0, w), 0.72 * edgeMag);
    vec4 res;
    if (abs(bias) > 0.08)
    {
        // Bias interpolation coordinates toward detected diagonal crease
        float s = clamp(abs(bias) * 0.65, 0.0, 0.45);
        vec2 ew = sw;
        if (bias > 0.0)
        {
            float d = (sw.x - sw.y);
            float adj = clamp(0.5 + (sw.x + sw.y - 1.0) * 0.5, 0.0, 1.0);
            ew = clamp(mix(sw, vec2(clamp(sw.x - d * s, 0.0, 1.0), clamp(sw.y + d * s, 0.0, 1.0)), 1.0 - abs(adj - 0.5)), 0.0, 1.0);
        }
        else
        {
            float d = (sw.x + sw.y - 1.0);
            ew = clamp(mix(sw, vec2(clamp(sw.x - d * s, 0.0, 1.0), clamp(sw.y - d * s, 0.0, 1.0)), 0.8), 0.0, 1.0);
        }
        if (uTcc != 0 && uAte != 0 && (uAtst == 6 || (uAtst == 5 && uAref > 0)))
        {
            float w00 = (1.0 - ew.x) * (1.0 - ew.y), w10 = ew.x * (1.0 - ew.y);
            float w01 = (1.0 - ew.x) * ew.y, w11 = ew.x * ew.y;
            float aSum = E.a * w00 + F.a * w10 + H.a * w01 + I.a * w11;
            vec3 rgbAvg = (aSum > 1e-4) ? (E.rgb * (E.a * w00) + F.rgb * (F.a * w10) + H.rgb * (H.a * w01) + I.rgb * (I.a * w11)) / aSum : vec3(0.0);
            res = vec4(rgbAvg, aSum);
        }
        else
        {
            res = mix(mix(E, F, ew.x), mix(H, I, ew.x), ew.y);
        }
    }
    else
    {
        if (uTcc != 0 && uAte != 0 && (uAtst == 6 || (uAtst == 5 && uAref > 0)))
        {
            float w00 = (1.0 - sw.x) * (1.0 - sw.y), w10 = sw.x * (1.0 - sw.y);
            float w01 = (1.0 - sw.x) * sw.y, w11 = sw.x * sw.y;
            float aSum = E.a * w00 + F.a * w10 + H.a * w01 + I.a * w11;
            vec3 rgbAvg = (aSum > 1e-4) ? (E.rgb * (E.a * w00) + F.rgb * (F.a * w10) + H.rgb * (H.a * w01) + I.rgb * (I.a * w11)) / aSum : vec3(0.0);
            res = vec4(rgbAvg, aSum);
        }
        else
        {
            res = mix(mix(E, F, sw.x), mix(H, I, sw.x), sw.y);
        }
    }
    // Light negative-lobe sharpening clamped strictly inside 2x2 neighborhood to prevent ringing
    vec4 lap = (B + F + H + D - 4.0 * E);
    vec4 cMin = min(min(E, F), min(H, I));
    vec4 cMax = max(max(E, F), max(H, I));
    float edgeFlat = clamp(edgeMag, 0.0, 1.0);
    if (edgeFlat > 0.15 && (uAte == 0 || min(min(E.a, F.a), min(H.a, I.a)) > 0.01))
    {
        vec4 sharp = res - 0.08 * edgeFlat * (E - 0.25 * (B + D + F + H) + 0.0 * lap);
        res.rgb = clamp(sharp.rgb, cMin.rgb, cMax.rgb);
    }
    return clamp(res, cMin, cMax) * 255.0;
}

vec4 sampleIndexedBilinear(vec2 sampleUv)
{
    vec2 f = sampleUv - 0.5;
    ivec2 i0 = ivec2(floor(f));
    vec2 w = f - floor(f);
    vec4 c00 = indexedTexel(i0);
    vec4 c10 = indexedTexel(i0 + ivec2(1, 0));
    vec4 c01 = indexedTexel(i0 + ivec2(0, 1));
    vec4 c11 = indexedTexel(i0 + ivec2(1, 1));
    if (uTcc != 0 && uAte != 0 && (uAtst == 6 || (uAtst == 5 && uAref > 0)))
    {
        float w00 = (1.0 - w.x) * (1.0 - w.y), w10 = w.x * (1.0 - w.y);
        float w01 = (1.0 - w.x) * w.y, w11 = w.x * w.y;
        float aSum = c00.a * w00 + c10.a * w10 + c01.a * w01 + c11.a * w11;
        vec3 rgbAvg = (aSum > 0.0)
            ? (c00.rgb * (c00.a * w00) + c10.rgb * (c10.a * w10) +
               c01.rgb * (c01.a * w01) + c11.rgb * (c11.a * w11)) / aSum
            : vec3(0.0);
        return vec4(rgbAvg, aSum) * 255.0;
    }
    return mix(mix(c00, c10, w.x), mix(c01, c11, w.x), w.y) * 255.0;
}

float clamp255(float v) { return clamp(floor(v), 0.0, 255.0); }

bool alphaPasses(float a)
{
    int ai = int(a);
    switch (uAtst)
    {
    case 0: return false;
    case 1: return true;
    case 2: return ai < uAref;
    case 3: return ai <= uAref;
    case 4: return ai == uAref;
    case 5: return ai >= uAref;
    case 6: return ai > uAref;
    default: return ai != uAref;
    }
}

vec3 blendSel(int sel, vec3 cs, vec3 cd) { return sel == 0 ? cs : sel == 1 ? cd : vec3(0.0); }

void main()
{
    uint zFrag = uint(clamp(gl_FragCoord.z, 0.0, 1.0) * uZAliasMax + 0.5);
    if (uZAlias != 0)
    {
        vec4 d = floor(texelFetch(uDest, ivec2(gl_FragCoord.xy), 0) * 255.0 + 0.5);
        uint zd = uint(d.r) | (uint(d.g) << 8) | (uint(d.b) << 16);
        int ztst = uZAlias - 1;
        bool pass = ztst == 1 || (ztst == 2 && zFrag >= zd) || (ztst == 3 && zFrag > zd);
        if (!pass) discard;
    }
    if (uDate != 0)
    {
        bool bit = texelFetch(uDest, ivec2(gl_FragCoord.xy), 0).a >= 0.5;
        if (bit != (uDatm != 0)) discard;
    }
    vec4 v = (uIip != 0) ? vCol : vColFlat;
    vec3 rgb = v.rgb;
    float a = v.a;
    if (uTme != 0)
    {
        // U = S/Q with the sign of Q: a negative Q flips both coordinates (the menu Kratos has one)
        float q = (abs(vSTQ.z) < 1e-30) ? 1e-30 : vSTQ.z;
        vec2 uv = (uFst != 0) ? vUV : (vSTQ.xy / q) * uTexDim;
        // at the internal scale a pixel samples between the GS's sample points: keep it inside the range the GS samples
        // (sprites), so filtering never reaches the texel beyond the primitive's last one
        uv = clamp(uv, vUVClamp.xy, vUVClamp.zw);
        // point sampling picks texel floor(u) of the GS's 1/16 texel coordinate: truncate like the GS (the 1/64 step
        // absorbs float interpolation error, a 1:1 copy lands exactly on texel edges)
        if (uLinear == 0 && uSpriteUpscale == 0)
            uv = floor(uv * 16.0 + 0.015625) / 16.0;
        vec4 t;
        if (uReinterp != 0)
        {
            ivec2 lim = max(ivec2(uTex0.z - 1, uTex0.w - 1), ivec2(0));
            if (uLinear != 0)
            {
                vec2 f = uv - 0.5;
                ivec2 i0 = ivec2(floor(f));
                vec2 w = f - floor(f);
                vec4 c00 = reinterpretTexel(clamp(i0, ivec2(0), lim));
                vec4 c10 = reinterpretTexel(clamp(i0 + ivec2(1, 0), ivec2(0), lim));
                vec4 c01 = reinterpretTexel(clamp(i0 + ivec2(0, 1), ivec2(0), lim));
                vec4 c11 = reinterpretTexel(clamp(i0 + ivec2(1, 1), ivec2(0), lim));
                t = mix(mix(c00, c10, w.x), mix(c01, c11, w.x), w.y) * 255.0;
            }
            else
            {
                ivec2 ip = clamp(ivec2(floor(uv)), ivec2(0), lim);
                t = reinterpretTexel(ip) * 255.0;
            }
        }
        else if (uSpriteUpscale != 0 && uZTex == 0)
        {
            t = sampleSuperXbr(uv);
        }
        else if (uIndexed != 0)
        {
            if (uLinear != 0)
            {
                if (uAniso <= 1)
                {
                    t = sampleIndexedBilinear(uv);
                }
                else
                {
                    vec2 dx = dFdx(uv);
                    vec2 dy = dFdy(uv);
                    float lx = length(dx);
                    float ly = length(dy);
                    vec2 majorAxis = (lx >= ly) ? dx : dy;
                    float lMax = max(lx, ly);
                    float lMin = min(lx, ly);
                    float ratio = lMax / max(lMin, 1e-4);
                    if (ratio > 1.25 && lMax > 0.75)
                    {
                        int taps = clamp(int(ceil(min(ratio, float(uAniso)))), 2, min(uAniso, 8));
                        vec2 stepUv = majorAxis / float(taps);
                        vec2 baseUv = uv - 0.5 * majorAxis + 0.5 * stepUv;
                        vec4 acc = vec4(0.0);
                        for (int i = 0; i < taps; ++i)
                        {
                            vec2 suv = clamp(baseUv + stepUv * float(i), vUVClamp.xy, vUVClamp.zw);
                            acc += sampleIndexedBilinear(suv);
                        }
                        t = acc / float(taps);
                    }
                    else
                    {
                        t = sampleIndexedBilinear(uv);
                    }
                }
            }
            else
                t = indexedTexel(ivec2(floor(uv))) * 255.0;
        }
        else if (uZTex != 0)
        {
            vec2 zhost = vec2(textureSize(uTex, 0)); // depth is always point sampled: the host texel's centre
            float zf = texture(uTex, (floor(uv * zhost / uTexSize + 0.001) + 0.5) / zhost).r;
            uint zi = uint(clamp(zf, 0.0, 1.0) * uZMax + 0.5);
            if (uZTex == 16)
            {
                vec3 rgb = vec3(float(zi & 31u), float((zi >> 5) & 31u), float((zi >> 10) & 31u)) * 8.0;
                t = vec4(rgb, ((zi & 0x8000u) != 0u) ? 128.0 : 0.0);
            }
            else
                t = vec4(float(zi & 255u), float((zi >> 8) & 255u), float((zi >> 16) & 255u), 128.0);
        }
        else if (uLinear == 0)
        {
            // the centre of the host texel (render targets are scaled) inside texel floor(u): never on a texel edge
            vec2 host = vec2(textureSize(uTex, 0));
            t = texture(uTex, (floor((uv + vec2(uRtHalfOffset)) * host / uTexSize + 0.001) + 0.5) / host) * 255.0;
        }
        else
            t = texture(uTex, (uv + vec2(uRtHalfOffset)) / uTexSize) * 255.0;
        t = floor(t + 0.5);
        if (uRtTex24 == 1)
            t.a = (uAem != 0 && t.r + t.g + t.b == 0.0) ? 0.0 : uTa0;
        else if (uRtTex24 == 2)
            t.a = (uAem != 0 && t.r + t.g + t.b == 0.0) ? 0.0 : ((t.a >= 128.0) ? uTa1 : uTa0);
        float ta = (uTcc != 0) ? t.a : v.a;
        if (uTfx == 0)
        {
            rgb = vec3(clamp255(t.r * v.r / 128.0), clamp255(t.g * v.g / 128.0), clamp255(t.b * v.b / 128.0));
            a = (uTcc != 0) ? clamp255(t.a * v.a / 128.0) : v.a;
        }
        else if (uTfx == 1)
        {
            rgb = t.rgb;
            a = ta;
        }
        else if (uTfx == 2)
        {
            rgb = vec3(clamp255(t.r * v.r / 128.0 + v.a), clamp255(t.g * v.g / 128.0 + v.a), clamp255(t.b * v.b / 128.0 + v.a));
            a = (uTcc != 0) ? clamp255(t.a + v.a) : v.a;
        }
        else
        {
            rgb = vec3(clamp255(t.r * v.r / 128.0 + v.a), clamp255(t.g * v.g / 128.0 + v.a), clamp255(t.b * v.b / 128.0 + v.a));
            a = ta;
        }
    }
    if (uPass != 0)
    {
        bool pass = (uAte == 0) || alphaPasses(a);
        if (uPass == 1 && !pass) discard;
        if (uPass == 2 && pass) discard;
        if (uPass == 2 && uFailTint != 0) { rgb = vec3(255.0, 0.0, 255.0); a = 128.0; }
    }
    if (uSwBlend == 1 && (uPabe == 0 || (uint(clamp(floor(a + 0.5), 0.0, 255.0)) & 0x80u) != 0u))
    {
        vec4 d = floor(texelFetch(uDest, ivec2(gl_FragCoord.xy), 0) * 255.0 + 0.5);
        vec3 cs = floor(rgb);
        float c = uAbcd.z == 0 ? a : uAbcd.z == 1 ? d.a : uFix;
        vec3 r = floor((blendSel(uAbcd.x, cs, d.rgb) - blendSel(uAbcd.y, cs, d.rgb)) * c / 128.0) + blendSel(uAbcd.w, cs, d.rgb);
        rgb = (uColClamp != 0) ? clamp(r, 0.0, 255.0) : r - 256.0 * floor(r / 256.0);
    }
    else if (uSwBlend == 2)
        rgb = vec3(min(a * uBlendScale, 1.0) * 255.0);
    else if (uSwBlend == 3)
        rgb = vec3(min(uFix / 128.0, 1.0) * 255.0);
    else if (uSwBlend == 4)
        rgb = vec3(clamp((uFix - 128.0) / 128.0, 0.0, 1.0) * 255.0);
    else if (uSwBlend == 5)
        rgb = clamp(rgb * (uFix / 128.0), 0.0, 255.0);
    else if (uSwBlend == 6)
        rgb = clamp(rgb * (1.0 + a * uBlendScale), 0.0, 255.0);
    else if (uSwBlend == 7)
        rgb = clamp(rgb * (1.0 + uFix / 128.0), 0.0, 255.0);
    if (uZAlias != 0 && uZAliasWrite != 0)
        rgb = vec3(float(zFrag & 255u), float((zFrag >> 8) & 255u), float((zFrag >> 16) & 255u));
    float f = min(a * uBlendScale, 1.0);
    float outA = (uFba != 0) ? float(uint(clamp(floor(a + 0.5), 0.0, 255.0)) | 0x80u) : a;
    oColor = vec4(rgb / 255.0, outA / 255.0);
    oBlend = vec4(f);
}
)";

    const char *kFsFastSource = R"(#version 330 core
noperspective in vec4 vCol;
flat in vec4 vColFlat;
noperspective in vec3 vSTQ;
noperspective in vec2 vUV;
flat in vec4 vUVClamp;
layout(location = 0, index = 0) out vec4 oColor;
layout(location = 0, index = 1) out vec4 oBlend;
uniform sampler2D uTex;
uniform vec2 uTexSize;
uniform vec2 uTexDim;
uniform int uTme, uFst, uTfx, uTcc, uIip, uLinear;
uniform int uRtTex24, uAem, uAte, uAtst, uAref, uPass, uFba;
uniform float uTa0, uTa1, uBlendScale, uRtHalfOffset;

float clamp255(float v) { return clamp(floor(v), 0.0, 255.0); }
bool alphaPasses(float a)
{
    int ai = int(a);
    if (uAtst == 6) return ai > uAref;
    if (uAtst == 5) return ai >= uAref;
    if (uAtst == 1) return true;
    if (uAtst == 2) return ai < uAref;
    if (uAtst == 3) return ai <= uAref;
    if (uAtst == 4) return ai == uAref;
    if (uAtst == 0) return false;
    return ai != uAref;
}
void main()
{
    vec4 v = (uIip != 0) ? vCol : vColFlat;
    vec3 rgb = v.rgb;
    float a = v.a;
    if (uTme != 0)
    {
        float q = (abs(vSTQ.z) < 1e-30) ? 1e-30 : vSTQ.z;
        vec2 uv = (uFst != 0) ? vUV : (vSTQ.xy / q) * uTexDim;
        uv = clamp(uv, vUVClamp.xy, vUVClamp.zw);
        vec4 t;
        if (uLinear == 0)
        {
            uv = floor(uv * 16.0 + 0.015625) / 16.0;
            vec2 host = vec2(textureSize(uTex, 0));
            t = texture(uTex, (floor((uv + vec2(uRtHalfOffset)) * host / uTexSize + 0.001) + 0.5) / host) * 255.0;
        }
        else
            t = texture(uTex, (uv + vec2(uRtHalfOffset)) / uTexSize) * 255.0;
        t = floor(t + 0.5);
        if (uRtTex24 == 1)
            t.a = (uAem != 0 && t.r + t.g + t.b == 0.0) ? 0.0 : uTa0;
        else if (uRtTex24 == 2)
            t.a = (uAem != 0 && t.r + t.g + t.b == 0.0) ? 0.0 : ((t.a >= 128.0) ? uTa1 : uTa0);
        float ta = (uTcc != 0) ? t.a : v.a;
        if (uTfx == 0)
        {
            rgb = vec3(clamp255(t.r * v.r / 128.0), clamp255(t.g * v.g / 128.0), clamp255(t.b * v.b / 128.0));
            a = (uTcc != 0) ? clamp255(t.a * v.a / 128.0) : v.a;
        }
        else if (uTfx == 1)
        {
            rgb = t.rgb;
            a = ta;
        }
        else
        {
            rgb = vec3(clamp255(t.r * v.r / 128.0 + v.a), clamp255(t.g * v.g / 128.0 + v.a), clamp255(t.b * v.b / 128.0 + v.a));
            a = (uTfx == 2 && uTcc != 0) ? clamp255(t.a + v.a) : (uTfx == 2 ? v.a : ta);
        }
    }
    if (uPass != 0)
    {
        bool pass = (uAte == 0) || alphaPasses(a);
        if (uPass == 1 && !pass) discard;
        if (uPass == 2 && pass) discard;
    }
    float f = min(a * uBlendScale, 1.0);
    float outA = (uFba != 0) ? float(uint(clamp(floor(a + 0.5), 0.0, 255.0)) | 0x80u) : a;
    oColor = vec4(rgb / 255.0, outA / 255.0);
    oBlend = vec4(f);
}
)";

    // Channel shuffle: the game moves bytes between the colour channels of a 32 bit target (or out of the Z buffer) by drawing
    // 8 px sprites through a 16 bit view of that memory. In a 16 bit view, the two 8 px halves of each 16 px column group are
    // the low and high halfwords of the same 8 owner pixels, so every such sprite is a halfword move between owner pixels:
    // one quad per 8x8 owner block, source = owner pixel of the texel (+ offset), halfword selected by uHs / uHd. The written
    // bytes are chosen by the colour mask (FBMSK). The alpha bit goes through TEXA (uTexa), the colour bits are copied.
    const char *kShuffleVs = R"(#version 330 core
layout(location = 0) in vec2 aPos;   // destination owner pixel (PS2 px)
layout(location = 1) in vec2 aOff;   // source owner pixel - destination owner pixel
uniform vec2 uInvSize;
flat out vec2 vOff;
void main()
{
    gl_Position = vec4(aPos * uInvSize * 2.0 - 1.0, 0.0, 1.0);
    vOff = aOff;
}
)";
    const char *kShuffleFs = R"(#version 330 core
flat in vec2 vOff;
out vec4 oColor;
uniform sampler2D uSrc;
uniform int uSrcZ;     // source is a depth buffer (Z words)
uniform float uZMax;
uniform int uHs, uHd;  // source / destination halfword (0 low = R,G; 1 high = B,A)
uniform float uScale;
uniform float uSrcScale;
uniform ivec4 uTexa;   // TA0 >> 7, TA1 >> 7, AEM: what the 16 bit texel's alpha bit becomes after expansion and re-packing
void main()
{
    ivec2 p = ivec2(floor(gl_FragCoord.xy * (uSrcScale / max(uScale, 0.001)))) + ivec2(round(vOff * uSrcScale));
    vec4 c;
    if (uSrcZ != 0)
    {
        uint z = uint(clamp(texelFetch(uSrc, p, 0).r, 0.0, 1.0) * uZMax + 0.5);
        c = vec4(float(z & 255u), float((z >> 8) & 255u), float((z >> 16) & 255u), float(z >> 24)) / 255.0;
    }
    else
        c = texelFetch(uSrc, p, 0);
    vec2 h = (uHs == 0) ? c.rg : c.ba;
    uint v = uint(h.x * 255.0 + 0.5) | (uint(h.y * 255.0 + 0.5) << 8);
    uint rgb = v & 0x7FFFu;
    uint a = (uTexa.z != 0 && rgb == 0u) ? 0u : uint((v & 0x8000u) != 0u ? uTexa.y : uTexa.x);
    v = rgb | (a << 15);
    h = vec2(float(v & 255u), float(v >> 8)) / 255.0;
    oColor = (uHd == 0) ? vec4(h, 0.0, 0.0) : vec4(0.0, 0.0, h);
}
)";

    struct ShuffleVertex
    {
        float x, y, ox, oy;
    };

    // Display output: copies one read circuit (offset DBX/DBY) into the presentation framebuffer; circuit 1 is blended over
    // circuit 2 by fixed-function blending (ALP or its own alpha x2).
    const char *kPresentVs = R"(#version 330 core
void main()
{
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    const char *kPresentFs = R"(#version 330 core
out vec4 oColor;
uniform sampler2D uSrc;
uniform ivec4 uSrcOffset; // x, y: source pixel of output pixel 0; z: 1 = CT24 (alpha 0x80); w: 1 = alpha x2 as blend factor
uniform int uSrcEdge; // first source row/column shown; the ones before it repeat it
uniform vec2 uSrcScale; // source RT scale / output scale
uniform float uCasSharpness; // <= 0 off, else 0..1 AMD FidelityFX CAS (MIT)
uniform int uFxaa;
uniform int uShadeBoost;
uniform vec4 uShadeParams; // x=brightness, y=contrast, z=saturation, w=gamma (1.0 = neutral)
uniform int uPostPreset;   // 0=Modern Clean, 1=Sengoku Vibrant, 2=Trinitron CRT, 3=Classic Soft
uniform int uPresentFilter; // 0=Bilinear, 1=Lanczos, 2=FSR1
uniform float uSrcSubpixY; // Fractional GL-pixel debob offset for odd upscales
float fxaaLuma(vec3 rgb)
{
    return dot(rgb, vec3(0.299, 0.587, 0.114));
}
float lanczos2Weight(float x)
{
    x = abs(x);
    if (x >= 2.0) return 0.0;
    if (x < 1e-4) return 1.0;
    float px = 3.14159265 * x;
    return (sin(px) / px) * (sin(px * 0.5) / (px * 0.5));
}
vec4 sampleSrcBilinear(vec2 srcPos, ivec2 size)
{
    vec2 lo = vec2(uSrcEdge) + 0.5;
    vec2 hi = max(lo, vec2(size) - 0.5);
    vec2 uv = clamp(srcPos, lo, hi) / vec2(size);
    return texture(uSrc, uv);
}
vec4 sampleSrcLanczos2(vec2 srcPos, ivec2 size)
{
    ivec2 loI = ivec2(uSrcEdge);
    ivec2 hiI = max(loI, size - ivec2(1));
    vec2 fcoord = srcPos - 0.5;
    ivec2 base = ivec2(floor(fcoord));
    vec2 frac = fcoord - vec2(base);
    vec4 acc = vec4(0.0);
    float wSum = 0.0;
    vec4 cMin = vec4(1e9);
    vec4 cMax = vec4(-1e9);
    for (int j = -1; j <= 2; ++j)
    {
        float wy = lanczos2Weight(float(j) - frac.y);
        for (int i = -1; i <= 2; ++i)
        {
            float wx = lanczos2Weight(float(i) - frac.x);
            float w = wx * wy;
            vec4 s = texelFetch(uSrc, clamp(base + ivec2(i, j), loI, hiI), 0);
            acc += s * w;
            wSum += w;
            if (i >= 0 && i <= 1 && j >= 0 && j <= 1)
            {
                cMin = min(cMin, s);
                cMax = max(cMax, s);
            }
        }
    }
    vec4 outC = acc / max(wSum, 1e-5);
    return vec4(clamp(outC.rgb, cMin.rgb, cMax.rgb), clamp(outC.a, 0.0, 1.0));
}
vec4 sampleSrcFsr1(vec2 srcPos, ivec2 size)
{
    ivec2 loI = ivec2(uSrcEdge);
    ivec2 hiI = max(loI, size - ivec2(1));
    vec2 fcoord = srcPos - 0.5;
    ivec2 base = ivec2(floor(fcoord));
    vec2 pp = fcoord - vec2(base);
    // 12-tap EASU neighborhood around 2x2 core (f, g, j, k)
    vec4 b = texelFetch(uSrc, clamp(base + ivec2(0, -1), loI, hiI), 0);
    vec4 c = texelFetch(uSrc, clamp(base + ivec2(1, -1), loI, hiI), 0);
    vec4 e = texelFetch(uSrc, clamp(base + ivec2(-1, 0), loI, hiI), 0);
    vec4 f = texelFetch(uSrc, clamp(base + ivec2(0, 0), loI, hiI), 0);
    vec4 g = texelFetch(uSrc, clamp(base + ivec2(1, 0), loI, hiI), 0);
    vec4 h = texelFetch(uSrc, clamp(base + ivec2(2, 0), loI, hiI), 0);
    vec4 i = texelFetch(uSrc, clamp(base + ivec2(-1, 1), loI, hiI), 0);
    vec4 j = texelFetch(uSrc, clamp(base + ivec2(0, 1), loI, hiI), 0);
    vec4 k = texelFetch(uSrc, clamp(base + ivec2(1, 1), loI, hiI), 0);
    vec4 l = texelFetch(uSrc, clamp(base + ivec2(2, 1), loI, hiI), 0);
    vec4 n = texelFetch(uSrc, clamp(base + ivec2(0, 2), loI, hiI), 0);
    vec4 o = texelFetch(uSrc, clamp(base + ivec2(1, 2), loI, hiI), 0);

    float lf = fxaaLuma(f.rgb), lg = fxaaLuma(g.rgb), lj = fxaaLuma(j.rgb), lk = fxaaLuma(k.rgb);
    float lb = fxaaLuma(b.rgb), lc = fxaaLuma(c.rgb), le = fxaaLuma(e.rgb), lh = fxaaLuma(h.rgb);
    float li = fxaaLuma(i.rgb), ll = fxaaLuma(l.rgb), ln = fxaaLuma(n.rgb), lo = fxaaLuma(o.rgb);

    vec2 grad = vec2(
        (1.0 - pp.x) * (1.0 - pp.y) * (lg - le) + pp.x * (1.0 - pp.y) * (lh - lf) +
        (1.0 - pp.x) * pp.y * (lk - li) + pp.x * pp.y * (ll - lj),
        (1.0 - pp.x) * (1.0 - pp.y) * (lj - lb) + pp.x * (1.0 - pp.y) * (lk - lc) +
        (1.0 - pp.x) * pp.y * (ln - lf) + pp.x * pp.y * (lo - lg));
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
        float w = (dist2 >= 4.0) ? 0.0 : lanczos2Weight(sqrt(dist2));
        acc += taps[t] * w;
        wSum += w;
    }
    vec4 cMin = min(min(f, g), min(j, k));
    vec4 cMax = max(max(f, g), max(j, k));
    vec4 outC = acc / max(wSum, 1e-5);
    return vec4(clamp(outC.rgb, cMin.rgb, cMax.rgb), clamp(outC.a, 0.0, 1.0));
}
vec3 fxaaFetch(ivec2 q, ivec2 lo, ivec2 hi)
{
    return texelFetch(uSrc, clamp(q, lo, hi), 0).rgb;
}
vec3 applyFxaa(ivec2 p, ivec2 size, vec3 rgbM)
{
    ivec2 lo = ivec2(uSrcEdge);
    ivec2 hi = max(lo, size - ivec2(1));
    vec3 rgbN = fxaaFetch(p + ivec2(0, -1), lo, hi);
    vec3 rgbS = fxaaFetch(p + ivec2(0, 1), lo, hi);
    vec3 rgbW = fxaaFetch(p + ivec2(-1, 0), lo, hi);
    vec3 rgbE = fxaaFetch(p + ivec2(1, 0), lo, hi);
    float lumaM = fxaaLuma(rgbM);
    float lumaN = fxaaLuma(rgbN);
    float lumaS = fxaaLuma(rgbS);
    float lumaW = fxaaLuma(rgbW);
    float lumaE = fxaaLuma(rgbE);
    float rangeMin = min(lumaM, min(min(lumaN, lumaS), min(lumaW, lumaE)));
    float rangeMax = max(lumaM, max(max(lumaN, lumaS), max(lumaW, lumaE)));
    float range = rangeMax - rangeMin;
    if (range < max(0.0312, rangeMax * 0.125))
        return rgbM;
    float lumaNW = fxaaLuma(fxaaFetch(p + ivec2(-1, -1), lo, hi));
    float lumaNE = fxaaLuma(fxaaFetch(p + ivec2(1, -1), lo, hi));
    float lumaSW = fxaaLuma(fxaaFetch(p + ivec2(-1, 1), lo, hi));
    float lumaSE = fxaaLuma(fxaaFetch(p + ivec2(1, 1), lo, hi));
    float lumaNS = lumaN + lumaS;
    float lumaWE = lumaW + lumaE;
    float subpix = clamp(abs(((2.0 * (lumaNS + lumaWE) + lumaNW + lumaNE + lumaSW + lumaSE) * (1.0 / 12.0)) - lumaM) / range, 0.0, 1.0);
    float subpixBlend = smoothstep(0.0, 1.0, subpix);
    subpixBlend = subpixBlend * subpixBlend * 0.75;
    float edgeHorz = abs(lumaNW + (-2.0 * lumaN) + lumaNE) + 2.0 * abs(lumaW + (-2.0 * lumaM) + lumaE) + abs(lumaSW + (-2.0 * lumaS) + lumaSE);
    float edgeVert = abs(lumaNW + (-2.0 * lumaW) + lumaSW) + 2.0 * abs(lumaN + (-2.0 * lumaM) + lumaS) + abs(lumaNE + (-2.0 * lumaE) + lumaSE);
    bool horzSpan = edgeHorz >= edgeVert;
    float luma1 = horzSpan ? lumaN : lumaW;
    float luma2 = horzSpan ? lumaS : lumaE;
    float grad1 = luma1 - lumaM;
    float grad2 = luma2 - lumaM;
    bool is1Steepest = abs(grad1) >= abs(grad2);
    float gradientScaled = 0.25 * max(abs(grad1), abs(grad2));
    float lumaLocalAvg = is1Steepest ? 0.5 * (luma1 + lumaM) : 0.5 * (luma2 + lumaM);
    ivec2 stepDir = horzSpan ? ivec2(0, is1Steepest ? -1 : 1) : ivec2(is1Steepest ? -1 : 1, 0);
    ivec2 tangent = horzSpan ? ivec2(1, 0) : ivec2(0, 1);
    vec2 posP = vec2(p) + vec2(stepDir) * 0.5;
    float lumaEnd1 = 0.0, lumaEnd2 = 0.0;
    bool done1 = false, done2 = false;
    int dist1 = 0, dist2 = 0;
    for (int i = 1; i <= 4; ++i)
    {
        if (!done1)
        {
            ivec2 q1 = p - tangent * i;
            lumaEnd1 = 0.5 * (fxaaLuma(fxaaFetch(q1, lo, hi)) + fxaaLuma(fxaaFetch(q1 + stepDir, lo, hi))) - lumaLocalAvg;
            done1 = abs(lumaEnd1) >= gradientScaled;
            dist1 = i;
        }
        if (!done2)
        {
            ivec2 q2 = p + tangent * i;
            lumaEnd2 = 0.5 * (fxaaLuma(fxaaFetch(q2, lo, hi)) + fxaaLuma(fxaaFetch(q2 + stepDir, lo, hi))) - lumaLocalAvg;
            done2 = abs(lumaEnd2) >= gradientScaled;
            dist2 = i;
        }
        if (done1 && done2) break;
    }
    bool goodSpan = ((lumaM - lumaLocalAvg) < 0.0) ? ((dist1 <= dist2 ? lumaEnd1 : lumaEnd2) >= 0.0) : ((dist1 <= dist2 ? lumaEnd1 : lumaEnd2) < 0.0);
    float edgeBlend = goodSpan ? max(0.0, 0.5 - float(min(dist1, dist2)) / float(max(1, dist1 + dist2))) : 0.0;
    float finalBlend = max(edgeBlend, subpixBlend);
    vec3 rgbEdge = mix(rgbM, fxaaFetch(p + stepDir, lo, hi), finalBlend);
    return rgbEdge;
}
vec3 applyShadeBoost(vec3 rgb, vec4 params)
{
    vec3 brtColor = rgb * params.x;
    float lum = dot(brtColor, vec3(0.2125, 0.7154, 0.0721));
    vec3 satColor = mix(vec3(lum), brtColor, params.z);
    vec3 conColor = mix(vec3(0.5), satColor, params.y);
    return clamp(pow(max(conColor, vec3(0.0)), vec3(1.0 / max(params.w, 0.05))), 0.0, 1.0);
}
vec3 casFetch(ivec2 q, ivec2 lo, ivec2 hi)
{
    vec3 s = texelFetch(uSrc, clamp(q, lo, hi), 0).rgb;
    return s * s;
}
vec3 applyCas(ivec2 p, ivec2 size, vec3 centerRgb, float sharpness, ivec2 stepPx)
{
    ivec2 lo = ivec2(uSrcEdge);
    ivec2 hi = max(lo, size - ivec2(1));
    vec3 b = casFetch(p + ivec2(0, -stepPx.y), lo, hi);
    vec3 d = casFetch(p + ivec2(-stepPx.x, 0), lo, hi);
    vec3 e = centerRgb * centerRgb;
    vec3 f = casFetch(p + ivec2(stepPx.x, 0), lo, hi);
    vec3 h = casFetch(p + ivec2(0, stepPx.y), lo, hi);
    vec3 mn = min(min(d, e), min(f, min(b, h)));
    vec3 mx = max(max(d, e), max(f, max(b, h)));
    float ampG = sqrt(clamp(min(mn.g, 1.0 - mx.g) / max(mx.g, 1e-5), 0.0, 1.0));
    float wG = ampG * (-1.0 / mix(8.0, 5.0, clamp(sharpness, 0.0, 1.0)));
    vec3 outLin = clamp(((b + d + f + h) * wG + e) / max(1.0 + 4.0 * wG, 1e-5), 0.0, 1.0);
    return sqrt(outLin);
}
vec3 applyPostPreset(vec3 rgb, ivec2 p, ivec2 size, int preset, ivec2 stepPx)
{
    if (preset == 1)
    {
        float lum = dot(rgb, vec3(0.2125, 0.7154, 0.0721));
        vec3 vib = mix(vec3(lum), rgb, 1.16);
        vib = vib * vib * (3.0 - 2.0 * clamp(vib, 0.0, 1.0));
        return clamp(mix(rgb, vib, 0.38) * vec3(1.02, 1.00, 0.98), 0.0, 1.0);
    }
    if (preset == 2)
    {
        vec2 uv = gl_FragCoord.xy / max(vec2(size), vec2(1.0));
        float scan = 0.89 + 0.11 * cos(gl_FragCoord.y / max(uSrcScale.y, 0.25) * 6.2831853);
        int subp = int(gl_FragCoord.x) % 3;
        vec3 grille = (subp == 0) ? vec3(1.04, 0.96, 0.96) : ((subp == 1) ? vec3(0.96, 1.04, 0.96) : vec3(0.96, 0.96, 1.04));
        vec2 d = (uv - 0.5) * 1.414;
        float vig = clamp(1.0 - 0.14 * dot(d, d), 0.72, 1.0);
        return clamp(rgb * scan * grille * vig * 1.06, 0.0, 1.0);
    }
    if (preset == 3)
    {
        ivec2 lo = ivec2(uSrcEdge);
        ivec2 hi = max(lo, size - ivec2(1));
        vec3 l = fxaaFetch(p + ivec2(-stepPx.x, 0), lo, hi);
        vec3 r = fxaaFetch(p + ivec2(stepPx.x, 0), lo, hi);
        vec3 soft = rgb * 0.64 + (l + r) * 0.18;
        return clamp(soft * vec3(1.01, 1.00, 0.96), 0.0, 1.0);
    }
    return rgb;
}
void main()
{
    vec2 srcPos = gl_FragCoord.xy * uSrcScale + vec2(uSrcOffset.xy) + vec2(0.0, uSrcSubpixY);
    ivec2 size = textureSize(uSrc, 0);
    bool inBounds = (srcPos.x >= float(uSrcEdge) && srcPos.y >= float(uSrcEdge) &&
                     srcPos.x < float(size.x) && srcPos.y < float(size.y));
    ivec2 p = clamp(ivec2(floor(srcPos)), ivec2(uSrcEdge), max(ivec2(uSrcEdge), size - ivec2(1)));
    bool exactOneToOne = (abs(uSrcScale.x - 1.0) < 1e-4 && abs(uSrcScale.y - 1.0) < 1e-4 && abs(uSrcSubpixY) < 1e-4);
    vec4 c = vec4(0.0);
    if (inBounds)
    {
        if (exactOneToOne)
            c = texelFetch(uSrc, p, 0);
        else if (uSrcScale.x > 1.01 || uSrcScale.y > 1.01)
        {
            vec2 invSz = 1.0 / max(vec2(size), vec2(1.0));
            vec2 d = 0.25 * uSrcScale;
            vec2 loF = vec2(float(uSrcEdge) + 0.5);
            vec2 hiF = max(loF, vec2(size) - vec2(0.5));
            c = 0.25 * (
                texture(uSrc, clamp(srcPos + vec2(-d.x, -d.y), loF, hiF) * invSz) +
                texture(uSrc, clamp(srcPos + vec2( d.x, -d.y), loF, hiF) * invSz) +
                texture(uSrc, clamp(srcPos + vec2(-d.x,  d.y), loF, hiF) * invSz) +
                texture(uSrc, clamp(srcPos + vec2( d.x,  d.y), loF, hiF) * invSz));
        }
        else if (uPresentFilter == 2)
            c = sampleSrcFsr1(srcPos, size);
        else if (uPresentFilter == 1)
            c = sampleSrcLanczos2(srcPos, size);
        else
            c = sampleSrcBilinear(srcPos, size);
    }
    vec3 rgb = c.rgb;
    ivec2 stepPx = max(ivec2(1), ivec2(floor(uSrcScale + 0.5)));
    if (inBounds && uFxaa != 0 && uSrcScale.x <= 1.25 && uSrcScale.y <= 1.25)
        rgb = applyFxaa(p, size, rgb);
    if (inBounds && uCasSharpness > 0.001)
        rgb = applyCas(p, size, rgb, uCasSharpness, stepPx);
    if (uShadeBoost != 0)
        rgb = applyShadeBoost(rgb, uShadeParams);
    if (inBounds && uPostPreset != 0)
        rgb = applyPostPreset(rgb, p, size, uPostPreset, stepPx);
    float a = (uSrcOffset.z != 0) ? 128.0 / 255.0 : c.a;
    oColor = vec4(rgb, (uSrcOffset.w != 0) ? min(1.0, a * 2.0) : a);
}
)";

    // CLUT fetch: output pixel i is the raw word of CLUT source pixel i (its x, y in uCoords) as the game's GS memory holds
    // it, read from the render target that owns that memory through the reinterpreting fetch (kind 0: the word's bytes).
    const char *kClutFsHead = R"(#version 330 core
out vec4 oColor;
)";
    const char *kClutFsMain = R"(
uniform usampler2D uCoords;
void main()
{
    uvec2 c = texelFetch(uCoords, ivec2(int(gl_FragCoord.x), 0), 0).rg;
    oColor = reinterpretTexel(ivec2(c));
}
)";

    const char *kSsaoFs = R"(#version 330 core
out vec4 oColor;
uniform sampler2D uDepth;
uniform vec2 uInvAoSize;
uniform vec2 uDepthTexel;
uniform vec2 uUvScale;
uniform vec2 uStepUv;
uniform int uSamples;
float readLinZ(vec2 uv)
{
    vec2 maxUv = max(uDepthTexel * 0.5, uUvScale - uDepthTexel * 0.5);
    float d = texture(uDepth, clamp(uv, uDepthTexel * 0.5, maxUv)).r;
    if (d <= 0.0032) return 0.0;
    return 1.0 / max(d, 1e-4);
}
float interleavedGrad(vec2 px)
{
    return fract(52.9829189 * fract(dot(px, vec2(0.06711056, 0.00583715))));
}
void main()
{
    vec2 uv = (gl_FragCoord.xy * uInvAoSize) * uUvScale;
    vec2 maxUv = max(uDepthTexel * 0.5, uUvScale - uDepthTexel * 0.5);
    float dCenter = texture(uDepth, clamp(uv, uDepthTexel * 0.5, maxUv)).r;
    if (dCenter <= 0.0032)
    {
        oColor = vec4(1.0);
        return;
    }
    float linC = 1.0 / max(dCenter, 1e-4);
    float linL = readLinZ(uv - vec2(uDepthTexel.x, 0.0));
    float linR = readLinZ(uv + vec2(uDepthTexel.x, 0.0));
    float linU = readLinZ(uv - vec2(0.0, uDepthTexel.y));
    float linD = readLinZ(uv + vec2(0.0, uDepthTexel.y));
    vec2 grad = vec2(0.0);
    if (linL > 0.0 && linR > 0.0 && abs(linR - linL) < linC * 0.25) grad.x = (linR - linL) * 0.5;
    if (linU > 0.0 && linD > 0.0 && abs(linD - linU) < linC * 0.25) grad.y = (linD - linU) * 0.5;

    float radiusPx = clamp(24.0 / max(linC * 0.035, 1.0), 5.0, 22.0);
    float angle0 = interleavedGrad(gl_FragCoord.xy) * 6.2831853;
    float bias = linC * 0.015 + 0.12;
    float range = max(linC * 0.16, 1.0);
    float occ = 0.0;
    int count = max(uSamples, 4);
    float fCount = float(count);
    for (int i = 0; i < count; ++i)
    {
        float fi = (float(i) + 0.5) / fCount;
        float r = sqrt(fi) * radiusPx;
        float a = angle0 + float(i) * 2.3999632;
        vec2 offPx = vec2(cos(a), sin(a)) * r;
        vec2 suv = uv + offPx * uStepUv;
        if (suv.x < 0.0 || suv.x > uUvScale.x || suv.y < 0.0 || suv.y > uUvScale.y)
            continue;
        float linS = readLinZ(suv);
        if (linS <= 0.0)
            continue;
        float planeZ = linC + dot((suv - uv) / uDepthTexel, grad);
        float diff = planeZ - linS;
        if (diff > bias && diff < range)
        {
            float rangeFalloff = 1.0 - smoothstep(range * 0.35, range, diff);
            occ += clamp((diff - bias) / (range * 0.45), 0.0, 1.0) * rangeFalloff;
        }
    }
    float strength = (count >= 12) ? 0.85 : 0.62;
    float ao = clamp(1.0 - (occ / fCount) * strength, 0.35, 1.0);
    oColor = vec4(ao, ao, ao, 1.0);
}
)";

    const char *kSsaoBlurFs = R"(#version 330 core
out vec4 oColor;
uniform sampler2D uAo;
uniform sampler2D uDepth;
uniform vec2 uInvAoSize;
uniform vec2 uUvScale;
float readLinZ(vec2 uv)
{
    vec2 maxUv = max(vec2(0.0005), uUvScale - vec2(0.0005));
    float d = texture(uDepth, clamp(uv, vec2(0.0005), maxUv)).r;
    return (d <= 0.0032) ? 0.0 : (1.0 / max(d, 1e-4));
}
void main()
{
    vec2 aoUv = gl_FragCoord.xy * uInvAoSize;
    vec2 dUv = aoUv * uUvScale;
    float linC = readLinZ(dUv);
    float aoC = texture(uAo, aoUv).r;
    if (linC <= 0.0)
    {
        oColor = vec4(1.0);
        return;
    }
    float sum = 0.0;
    float wSum = 0.0;
    float maxDiff = max(linC * 0.07, 0.5);
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            vec2 sAoUv = aoUv + vec2(float(x), float(y)) * uInvAoSize;
            float linS = readLinZ(sAoUv * uUvScale);
            if (linS <= 0.0) continue;
            float zDiff = abs(linC - linS);
            float w = exp(-0.35 * float(x * x + y * y)) * clamp(1.0 - zDiff / maxDiff, 0.0, 1.0);
            sum += texture(uAo, sAoUv).r * w;
            wSum += w;
        }
    }
    float res = (wSum > 1e-4) ? (sum / wSum) : aoC;
    oColor = vec4(res, res, res, 1.0);
}
)";

    const char *kSsaoCompFs = R"(#version 330 core
out vec4 oColor;
uniform sampler2D uAo;
uniform vec2 uInvRtSize;
void main()
{
    float ao = texture(uAo, gl_FragCoord.xy * uInvRtSize).r;
    oColor = vec4(ao, ao, ao, 1.0);
}
)";

    const char *kBloomBrightFs = R"(#version 330 core
out vec4 oColor;
uniform sampler2D uSrc;
uniform vec2 uInvDstSize;
uniform int uVfxBoost;
void main()
{
    vec2 uv = gl_FragCoord.xy * uInvDstSize;
    vec2 dx = vec2(uInvDstSize.x * 0.5, 0.0);
    vec2 dy = vec2(0.0, uInvDstSize.y * 0.5);
    vec3 c0 = texture(uSrc, uv - dx - dy).rgb;
    vec3 c1 = texture(uSrc, uv + dx - dy).rgb;
    vec3 c2 = texture(uSrc, uv - dx + dy).rgb;
    vec3 c3 = texture(uSrc, uv + dx + dy).rgb;
    vec3 rgb = clamp((c0 + c1 + c2 + c3) * 0.25, 0.0, 1.0);
    vec3 lin = rgb * rgb;
    float br = max(lin.r, max(lin.g, lin.b));
    if (uVfxBoost != 0)
    {
        float mn = min(lin.r, min(lin.g, lin.b));
        float sat = br - mn;
        float energy = br + sat * 0.65;
        float thr = mix(0.66, 0.34, clamp(sat * 3.0, 0.0, 1.0));
        float knee = 0.26;
        float soft = clamp(energy - thr + knee, 0.0, 2.0 * knee);
        soft = (soft * soft) / max(4.0 * knee, 1e-5);
        float contrib = max(soft, energy - thr) / max(energy, 1e-4);
        float weight = (sat < 0.08 && br < 0.72) ? 0.55 : (1.0 + sat * 0.85);
        oColor = vec4(lin * max(contrib, 0.0) * weight, 1.0);
        return;
    }
    float threshold = 0.62;
    float knee = 0.22;
    float soft = clamp(br - threshold + knee, 0.0, 2.0 * knee);
    soft = (soft * soft) / max(4.0 * knee, 1e-5);
    float contrib = max(soft, br - threshold) / max(br, 1e-4);
    oColor = vec4(lin * max(contrib, 0.0), 1.0);
}
)";

    const char *kKawaseDownFs = R"(#version 330 core
out vec4 oColor;
uniform sampler2D uSrc;
uniform vec2 uHalfTexel;
uniform vec2 uInvDstSize;
void main()
{
    vec2 uv = gl_FragCoord.xy * uInvDstSize;
    vec3 sum = texture(uSrc, uv).rgb * 4.0;
    sum += texture(uSrc, uv - uHalfTexel).rgb;
    sum += texture(uSrc, uv + uHalfTexel).rgb;
    sum += texture(uSrc, uv + vec2(uHalfTexel.x, -uHalfTexel.y)).rgb;
    sum += texture(uSrc, uv - vec2(uHalfTexel.x, -uHalfTexel.y)).rgb;
    oColor = vec4(sum * 0.125, 1.0);
}
)";

    const char *kKawaseUpFs = R"(#version 330 core
out vec4 oColor;
uniform sampler2D uSrc;
uniform vec2 uHalfTexel;
uniform vec2 uInvDstSize;
uniform float uWeight;
void main()
{
    vec2 uv = gl_FragCoord.xy * uInvDstSize;
    vec3 sum = texture(uSrc, uv + vec2(-uHalfTexel.x * 2.0, 0.0)).rgb;
    sum += texture(uSrc, uv + vec2(uHalfTexel.x * 2.0, 0.0)).rgb;
    sum += texture(uSrc, uv + vec2(0.0, -uHalfTexel.y * 2.0)).rgb;
    sum += texture(uSrc, uv + vec2(0.0, uHalfTexel.y * 2.0)).rgb;
    sum += texture(uSrc, uv + vec2(-uHalfTexel.x, uHalfTexel.y)).rgb * 2.0;
    sum += texture(uSrc, uv + vec2(uHalfTexel.x, uHalfTexel.y)).rgb * 2.0;
    sum += texture(uSrc, uv + vec2(-uHalfTexel.x, -uHalfTexel.y)).rgb * 2.0;
    sum += texture(uSrc, uv + vec2(uHalfTexel.x, -uHalfTexel.y)).rgb * 2.0;
    oColor = vec4((sum / 12.0) * uWeight, 1.0);
}
)";

    const char *kHdrCompFs = R"(#version 330 core
out vec4 oColor;
uniform sampler2D uScene;
uniform sampler2D uBloom;
uniform sampler2D uDepth;
uniform vec2 uInvRtSize;
uniform vec2 uDepthInvSize;
uniform vec2 uDepthUvScale;
uniform int uUseBloom;
uniform float uBloomStrength;
uniform int uTonemap; // 0=Off, 1=ACES, 2=Filmic
uniform vec4 uFogColor; // rgb=sRGB fog color, a=density
uniform vec4 uFogRange; // x=nearLin, y=farLin, z=maxOpacity, w=mode
uniform vec4 uR2Fx;     // x=rimStrength, y=contactWaterOn, z=sunShafts(0/1/2)+cinemaGrade(+4)+cbMode*8, w=animeEdge(+1)+photoDof(+2)+levelB(+4)+taa(+8)
float readDepthZ(vec2 duv)
{
    vec2 maxUv = max(uDepthInvSize * 0.5, uDepthUvScale - uDepthInvSize * 0.5);
    float d = texture(uDepth, clamp(duv, uDepthInvSize * 0.5, maxUv)).r;
    if (d <= 0.0032) return 0.0;
    return 1.0 / max(d, 1e-4);
}
vec3 acesNarkowicz(vec3 x)
{
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}
vec3 filmicHablePartial(vec3 x)
{
    const float A = 0.15, B = 0.50, C = 0.10, D = 0.20, E = 0.02, F = 0.30;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}
vec3 filmicHable(vec3 x)
{
    return clamp(filmicHablePartial(x * 1.6) / filmicHablePartial(vec3(3.6)), 0.0, 1.0);
}
void main()
{
    vec2 uv = gl_FragCoord.xy * uInvRtSize;
    vec4 sc = texture(uScene, uv);
    vec3 lin = pow(max(sc.rgb, vec3(0.0)), vec3(2.2));
    if (uFogRange.w > 0.5 || uR2Fx.x > 0.01 || uR2Fx.y > 0.5 || uR2Fx.z > 0.5 || uR2Fx.w > 0.5)
    {
        vec2 duv = gl_FragCoord.xy * uDepthInvSize;
        float linC = readDepthZ(duv);
        if (linC > 0.0)
        {
            float linL = readDepthZ(duv - vec2(uDepthInvSize.x, 0.0));
            float linR = readDepthZ(duv + vec2(uDepthInvSize.x, 0.0));
            float linU = readDepthZ(duv - vec2(0.0, uDepthInvSize.y));
            float linD = readDepthZ(duv + vec2(0.0, uDepthInvSize.y));
            float jump = max(linC * 0.18, 0.35);
            float l = (linL > 0.0 && abs(linL - linC) < jump) ? linL : linC;
            float r = (linR > 0.0 && abs(linR - linC) < jump) ? linR : linC;
            float u = (linU > 0.0 && abs(linU - linC) < jump) ? linU : linC;
            float dn = (linD > 0.0 && abs(linD - linC) < jump) ? linD : linC;
            float normScale = 1.0 / max(linC * 0.018, 0.06);
            vec3 nrm = normalize(vec3((l - r) * normScale, (u - dn) * normScale, 1.0));
            int wBits = int(floor(uR2Fx.w + 0.25));
            bool useEdge   = ((wBits & 1) != 0);
            bool useDof    = ((wBits & 2) != 0);
            bool useLevelB = ((wBits & 4) != 0);
            bool useTaa    = ((wBits & 8) != 0);
            if (useTaa)
            {
                vec3 t0 = pow(max(texture(uScene, clamp(uv + vec2( uInvRtSize.x,  0.0), 0.0, 1.0)).rgb, vec3(0.0)), vec3(2.2));
                vec3 t1 = pow(max(texture(uScene, clamp(uv + vec2(-uInvRtSize.x,  0.0), 0.0, 1.0)).rgb, vec3(0.0)), vec3(2.2));
                vec3 t2 = pow(max(texture(uScene, clamp(uv + vec2( 0.0,  uInvRtSize.y), 0.0, 1.0)).rgb, vec3(0.0)), vec3(2.2));
                vec3 t3 = pow(max(texture(uScene, clamp(uv + vec2( 0.0, -uInvRtSize.y), 0.0, 1.0)).rgb, vec3(0.0)), vec3(2.2));
                vec3 nbrMin = min(min(t0, t1), min(t2, t3));
                vec3 nbrMax = max(max(t0, t1), max(t2, t3));
                vec3 avgNbr = 0.25 * (t0 + t1 + t2 + t3);
                lin = clamp(mix(lin, avgNbr, 0.28), min(lin, nbrMin), max(lin, nbrMax));
            }
            if (useLevelB)
            {
                // Prototype Level B: screen-space directional key + warm point light + subtle contact AO
                vec3 sunDir = normalize(vec3(0.45, 0.72, 0.52));
                float ndl = clamp(dot(nrm, sunDir), 0.0, 1.0);
                vec3 ptPos = vec3(0.50, 0.42, 0.0);
                vec2 pVec = uv - ptPos.xy;
                float pAtten = 1.0 / (1.0 + dot(pVec, pVec) * 9.0);
                float distFadeB = smoothstep(140.0, 8.0, linC);
                vec3 keyLight = vec3(1.06, 0.99, 0.90) * (0.86 + 0.28 * ndl);
                vec3 dynPt = vec3(1.05, 0.68, 0.34) * (pAtten * 0.24 * distFadeB);
                float occNbr = 0.25 * (l + r + u + dn);
                float ao = 1.0 - clamp((linC - occNbr) / max(linC * 0.06, 0.25), 0.0, 1.0) * 0.20 * distFadeB;
                lin = lin * keyLight * ao + dynPt * lin;
            }
            if (useDof)
            {
                float blurAmt = smoothstep(32.0, 120.0, linC);
                if (blurAmt > 0.02)
                {
                    vec2 off = uInvRtSize * (1.2 + 2.6 * blurAmt);
                    vec3 d0 = pow(max(texture(uScene, clamp(uv + vec2( off.x,  0.0), 0.0, 1.0)).rgb, vec3(0.0)), vec3(2.2));
                    vec3 d1 = pow(max(texture(uScene, clamp(uv + vec2(-off.x,  0.0), 0.0, 1.0)).rgb, vec3(0.0)), vec3(2.2));
                    vec3 d2 = pow(max(texture(uScene, clamp(uv + vec2( 0.0,  off.y), 0.0, 1.0)).rgb, vec3(0.0)), vec3(2.2));
                    vec3 d3 = pow(max(texture(uScene, clamp(uv + vec2( 0.0, -off.y), 0.0, 1.0)).rgb, vec3(0.0)), vec3(2.2));
                    lin = mix(lin, 0.25 * (d0 + d1 + d2 + d3), blurAmt * 0.65);
                }
            }
            if (useEdge)
            {
                float maxNbr = max(max(linL > 0.0 ? linL : linC, linR > 0.0 ? linR : linC),
                                   max(linU > 0.0 ? linU : linC, linD > 0.0 ? linD : linC));
                float sil = smoothstep(0.14, 0.38, (maxNbr - linC) / max(linC, 1.0));
                float edgeFade = smoothstep(130.0, 12.0, linC);
                lin *= (1.0 - sil * 0.42 * edgeFade);
            }
            if (uR2Fx.y > 0.5)
            {
                float avgNbr = 0.25 * (l + r + u + dn);
                float cav = clamp((avgNbr - linC) / max(linC * 0.045, 0.18), 0.0, 1.0);
                float nearFade = smoothstep(115.0, 10.0, linC);
                lin *= (1.0 - cav * 0.22 * nearFade);
                float luma = dot(lin, vec3(0.2126, 0.7152, 0.0722));
                float horiz = clamp((abs(nrm.y) - 0.52) / 0.38, 0.0, 1.0) * (1.0 - clamp(abs(nrm.x) * 1.4, 0.0, 1.0));
                float darkWet = clamp((0.35 - luma) / 0.30, 0.0, 1.0);
                float sheen = horiz * darkWet * smoothstep(85.0, 8.0, linC);
                lin += mix(vec3(0.03, 0.045, 0.07), uFogColor.rgb * 0.08, 0.35) * sheen;
            }
            if (uR2Fx.x > 0.01)
            {
                float fres = pow(clamp(1.0 - abs(nrm.z), 0.0, 1.0), 2.3);
                float keyBias = 0.55 + 0.45 * clamp(nrm.y, 0.0, 1.0);
                float distFade = smoothstep(145.0, 9.0, linC) * smoothstep(2.0, 5.0, linC);
                float lumBoost = 0.65 + 0.65 * clamp(dot(lin, vec3(0.299, 0.587, 0.114)), 0.0, 1.0);
                vec3 rimCol = mix(vec3(0.75, 0.84, 1.0), lin * 1.45 + vec3(0.22), 0.5);
                lin += rimCol * (fres * keyBias * distFade * lumBoost * uR2Fx.x);
            }
            if (uFogRange.w > 0.5)
            {
                // Adapt fog brightness & hue mildly to the scene's own sky/ambient luma
                // so night stages get deep moody haze rather than bright daylight mist.
                vec3 s0 = pow(max(texture(uScene, vec2(0.18, 0.14)).rgb, vec3(0.0)), vec3(2.2));
                vec3 s1 = pow(max(texture(uScene, vec2(0.82, 0.14)).rgb, vec3(0.0)), vec3(2.2));
                vec3 s2 = pow(max(texture(uScene, vec2(0.50, 0.86)).rgb, vec3(0.0)), vec3(2.2));
                vec3 sceneAmb = (s0 + s1 + s2) * (1.0 / 3.0);
                float ambLuma = dot(sceneAmb, vec3(0.2126, 0.7152, 0.0722));
                float ambScale = clamp(ambLuma * 2.4 + 0.14, 0.18, 1.0);
                vec3 fogLin = pow(max(uFogColor.rgb, vec3(0.0)), vec3(2.2)) * ambScale;
                fogLin = mix(fogLin, sceneAmb * 1.15, 0.32);

                float fNorm = smoothstep(uFogRange.x, uFogRange.y, linC);
                float fAmt = clamp((1.0 - exp(-fNorm * uFogColor.a)) * uFogRange.z, 0.0, uFogRange.z);
                lin = mix(lin, fogLin, fAmt);
            }
        }
    }
    if (uUseBloom != 0)
        lin += max(texture(uBloom, uv).rgb, vec3(0.0)) * uBloomStrength;
    float zRaw = uR2Fx.z;
    float cbMode = floor((zRaw + 0.1) / 8.0);
    float zPacked = zRaw - cbMode * 8.0;
    bool useGrade = (zPacked >= 3.5);
    float sunLv = useGrade ? (zPacked - 4.0) : zPacked;
    if (sunLv > 0.5)
    {
        vec2 sunPos = vec2(0.52, 0.16);
        vec2 delta = (sunPos - uv) * 0.18;
        vec3 shaft = vec3(0.0);
        vec2 sUv = uv;
        for (int i = 0; i < 4; ++i)
        {
            sUv += delta;
            vec3 sCol = pow(max(texture(uScene, clamp(sUv, 0.0, 1.0)).rgb, vec3(0.0)), vec3(2.2));
            float sLum = dot(sCol, vec3(0.2126, 0.7152, 0.0722));
            shaft += sCol * smoothstep(0.45, 0.92, sLum);
        }
        float shaftStr = (sunLv > 1.5) ? 0.11 : 0.06;
        float topBias = smoothstep(0.95, 0.10, uv.y);
        lin += (shaft * 0.25) * vec3(1.08, 0.98, 0.84) * (shaftStr * (0.45 + 0.55 * topBias));
    }
    if (uTonemap == 1)
        lin = acesNarkowicz(lin * 1.15);
    else if (uTonemap == 2)
        lin = filmicHable(lin * 1.12);
    if (useGrade)
    {
        float gLum = dot(lin, vec3(0.2126, 0.7152, 0.0722));
        vec3 coolShad = vec3(0.94, 0.97, 1.05);
        vec3 warmHigh = vec3(1.06, 1.01, 0.94);
        lin *= mix(coolShad, warmHigh, smoothstep(0.10, 0.75, gLum));
        lin = mix(lin, lin * lin * (3.0 - 2.0 * lin), 0.22);
        vec2 vc = uv * 2.0 - 1.0;
        float vig = 1.0 - dot(vc, vc) * 0.14;
        lin *= clamp(vig, 0.72, 1.0);
    }
    if (cbMode > 0.5)
    {
        // Daltonization-inspired subtle shift for Protanopia(1)/Deuteranopia(2)/Tritanopia(3)
        if (cbMode < 1.5)
            lin = vec3(0.567 * lin.r + 0.433 * lin.g, 0.558 * lin.r + 0.442 * lin.g, 0.242 * lin.g + 0.758 * lin.b);
        else if (cbMode < 2.5)
            lin = vec3(0.625 * lin.r + 0.375 * lin.g, 0.700 * lin.r + 0.300 * lin.g, 0.300 * lin.g + 0.700 * lin.b);
        else
            lin = vec3(0.950 * lin.r + 0.050 * lin.g, 0.433 * lin.g + 0.567 * lin.b, 0.475 * lin.g + 0.525 * lin.b);
    }
    vec3 outRgb = pow(clamp(lin, 0.0, 1.0), vec3(1.0 / 2.2));
    oColor = vec4(outRgb, sc.a);
}
)";

    // GS vertex as sent to the GPU.
    struct HwVertex
    {
        float x, y, z;
        float r, g, b, a;
        float s, t, q;
        float u, v;
        float cu0 = -1e30f, cv0 = -1e30f, cu1 = 1e30f, cv1 = 1e30f; // texel range the GS samples (sprites)
    };

    struct Texture
    {
        GLuint id = 0;
        uint32_t width = 0, height = 0;
        uint32_t blockLo = 0, blockHi = 0;
        bool valid = false;
        bool sharedId = false; // GL texture owned by indexContentCache
        bool hasMipmaps = false;
        uint64_t lastUse = 0;
        uint64_t allocatedBytes = 0;
        uint64_t srcHash = 0;
        bool srcHashed = false;
        uint64_t pixelHash = 0;
        bool pixelHashed = false;
        GLint cachedMinFilter = 0, cachedMagFilter = 0, cachedWrapS = 0, cachedWrapT = 0;
    };

    struct RenderTarget
    {
        GLuint color = 0, depth = 0, fbo = 0;
        // GS keeps one depth region per ZBP: switching ZBP must not reuse another region's depth contents.
        std::unordered_map<uint32_t, GLuint> depthByZbp;
        uint32_t fbp = 0, fbw = 1, activeFbw = 1; // PS2 page base, allocated backing width, and latest draw FBW in 64 px units
        uint8_t psm = 0;
        uint32_t zbp = ~0u;
        uint32_t pxW = 0, pxH = 0; // size in PS2 pixels
        uint32_t glW = 0, glH = 0;
        float targetScale = 1.0f;
        bool depthCleared = false;
        uint64_t version = 1, lastDrawSeq = 0;
        uint64_t rowDrawSeq[32] = {}; // per page-row writeSeq so draws to upper rows don't alias uploads in lower rows
        uint64_t pageDrawSeq[32][16] = {}; // per (row, col) page writeSeq when col < 16
        uint64_t lastDepthSeq = 0; // writeSeq of the last draw that wrote this target's depth (memory at zbp)
        uint32_t usedW = 0, usedH = 0; // PS2 pixels touched by draws (scissor extents)
        uint8_t lastOfyMod16 = 0;      // subpixel XYOFFSET.OFY & 0xF of draws into this target (field-mode de-bobbing)
        bool has3dDepth = false, ssaoApplied = false, hdrBloomApplied = false;
        uint8_t lastZpsm = 0x3Au;
        GLint cachedMinFilter = 0, cachedMagFilter = 0, cachedWrapS = 0, cachedWrapT = 0;
    };

    inline uint64_t fastHash64(const uint8_t *data, size_t len)
    {
        uint64_t h = 0x9E3779B97F4A7C15ull ^ (len * 0xBF58476D1CE4E5B9ull);
        size_t i = 0;
        for (; i + 8u <= len; i += 8u)
        {
            uint64_t w;
            std::memcpy(&w, data + i, 8u);
            h ^= w * 0x94D049BB133111EBull;
            h = (h << 27) | (h >> 37);
            h = h * 5u + 0x52DCE729ull;
        }
        for (; i < len; ++i)
        {
            h ^= data[i];
            h *= 0x100000001B3ull;
        }
        h ^= h >> 33;
        h *= 0xFF51AFD7ED558CCDull;
        h ^= h >> 33;
        return h;
    }

    uint32_t pageRowsFor(uint32_t psm)
    {
        switch (psm & 0x3F)
        {
        case 0x13: return 64u;                                  // T8 (128x64 page)
        case 0x14: return 128u;                                 // T4 (128x128 page)
        case 0x02: case 0x0A: case 0x32: case 0x3A: return 64u; // 16 bit (64x64 page)
        default: return 32u;                                    // 32/24/T8H/T4HL/T4HH (64x32 page)
        }
    }

    // conservative block (256 B) span of `rows` rows of a buffer `bw` (64 px units) wide starting at `bp`
    uint32_t spanBlocks(uint32_t psm, uint32_t bw, uint32_t rows, uint32_t bp = 0u)
    {
        const uint32_t pr = pageRowsFor(psm);
        const uint32_t pagesDown = std::max<uint32_t>(1u, (rows + pr - 1u) / pr);
        const uint32_t p = psm & 0x3Fu;
        const uint32_t bwEff = std::max<uint32_t>(1u, bw);
        const uint32_t slack = bp & 31u;
        if (p == 0x13u || p == 0x14u)
            return (pagesDown - 1u) * (bwEff * 16u) + std::max<uint32_t>(32u, ((bwEff + 1u) >> 1) * 32u) + slack;
        return pagesDown * bwEff * 32u + slack;
    }
}

struct GSHwBackend::Impl
{
    bool xferWatchHit = false; // GOW_GS_HW_XFERWATCH: log the next upload's first bytes
    GSTextureStore store; // uploaded texture bytes + CLUT (no rasteriser, no framebuffer)
    GSGL::Context context;
    ps2x::gs_shader_cache::DiskShaderCache shaderCache;
    bool initialized = false, failed = false;
    uint8_t *vram = nullptr;
    uint32_t vramSize = 0;

    float scale = 2.0f;
    uint32_t lastPresentDisplayW = 512u;
    uint64_t prev3dCalls = 0u;
    uint32_t framesWithout3d = 10u;
    bool hudFullScreenOverlay = false;
    GSGL::FrameLatencyCap frameLatency;
    GLuint program = 0, fastProgram = 0, vao = 0, vbo = 0;
    static constexpr uint32_t kVertexRingBytes = 32u << 20;
    static constexpr uint32_t kRingSegments = 4u;
    static constexpr uint32_t kRingSegmentBytes = kVertexRingBytes / kRingSegments;
    GLuint vertexRingOffset = 0;
    uint32_t vertexRingSegment = 0;
    uint8_t *vertexRingMap = nullptr;
    GLsync vertexSegmentFence[kRingSegments] = {};
    bool vertexRing = false;
    GLuint spillVbo = 0;
    GLint locInvSize = -1, locTex = -1, locTexSize = -1, locTexDim = -1, locTme = -1, locFst = -1, locTfx = -1, locTcc = -1, locIip = -1,
          locAte = -1, locFailTint = -1, locAtst = -1, locAref = -1, locPass = -1, locBlendScale = -1, locRtTex24 = -1, locTa0 = -1, locTa1 = -1, locReinterp = -1, locDate = -1, locDatm = -1, locDest = -1, locZTex = -1, locZMax = -1, locTables = -1, locRtColor = -1, locPalette = -1, locTexFmt = -1, locTexFmt2 = -1,
          locRtFmt = -1, locRtFmt2 = -1, locTex0 = -1, locRtPx = -1, locAem = -1;
    GLint locIndexed = -1, locLinear = -1, locAniso = -1, locSpriteUpscale = -1, locWrap = -1, locIdxPalette = -1, locRtHalfOffset = -1;
    GLint locSwBlend = -1, locColClamp = -1, locPabe = -1, locFba = -1, locAbcd = -1, locFix = -1, locZAlias = -1, locZAliasWrite = -1, locZAliasMax = -1;
    struct FastLocs
    {
        GLint invSize = -1, tex = -1, texSize = -1, texDim = -1, tme = -1, fst = -1, tfx = -1, tcc = -1, iip = -1, linear = -1;
        GLint rtTex24 = -1, ta0 = -1, ta1 = -1, aem = -1, ate = -1, atst = -1, aref = -1, pass = -1, blendScale = -1, rtHalfOffset = -1, fba = -1;
    } fastLocs;

    GLuint tableTex = 0, paletteTex = 0;
    GLuint presentProgram = 0, presentVao = 0, presentFbo = 0, presentTex = 0;
    GLint locPresentSrc = -1, locPresentOffset = -1, locPresentEdge = -1, locPresentScale = -1, locPresentCas = -1;
    GLint locPresentFxaa = -1, locPresentShadeBoost = -1, locPresentShadeParams = -1, locPresentPostPreset = -1, locPresentFilter = -1, locPresentSubpixY = -1;
    float maxHwAniso = 1.0f;
    uint32_t maxTexSize = 8192u;
    std::unordered_set<GLuint> mippedReplacements;
    uint32_t presentW = 0, presentH = 0;
    GLuint shuffleProgram = 0, shuffleVao = 0, shuffleVbo = 0;
    static constexpr uint32_t kShuffleRingSegments = 4;
    static constexpr uint32_t kShuffleRingSegmentBytes = 2u * 1024u * 1024u;
    static constexpr uint32_t kShuffleRingBytes = kShuffleRingSegments * kShuffleRingSegmentBytes;
    bool shuffleRing = false;
    uint8_t *shuffleRingMap = nullptr;
    uint32_t shuffleRingOffset = 0, shuffleRingSegment = 0;
    GLsync shuffleSegmentFence[kShuffleRingSegments] = {};
    GLuint shuffleCopyTex = 0, shuffleCopyFbo = 0;
    uint32_t shuffleCopyW = 0, shuffleCopyH = 0;
    uint32_t shuffleMaxSrcX = 0, shuffleMaxSrcY = 0;
    bool shuffleSelfOffset = false;
    std::array<uint8_t, 256u * 64u> shuffleWrittenHalf{};
    GLint locShTexa = -1;
    GLint locShInvSize = -1, locShSrc = -1, locShSrcZ = -1, locShZMax = -1, locShHs = -1, locShHd = -1, locShScale = -1, locShSrcScale = -1;
    // queued shuffle sprites of one state, as owner-space quads per (source half, destination half)
    std::vector<ShuffleVertex> shuffleQuads[4];
    GSDrawState shuffleState{};
    bool haveShuffle = false;
    int shuffleWhy = 0; // debug: which tryShuffle check rejected the last sprite
    RenderTarget *shuffleDst = nullptr, *shuffleSrc = nullptr;
    bool shuffleSrcZ = false;
    std::unordered_map<uint32_t, std::vector<uint16_t>> ownerInverse; // psm -> in-page word index -> y * 64 + x
    std::unordered_map<const uint16_t *, uint32_t> tableOffset;
    std::unordered_map<uint32_t, uint32_t> inverseOffset; // psm -> offset of the inverse page table

    // GL state, texture-sampler, and uniform shadow caches (GOW_GS_STATE_CACHE=0 disables)
    bool stateCacheOn = !(std::getenv("GOW_GS_STATE_CACHE") && std::getenv("GOW_GS_STATE_CACHE")[0] == '0');
    GLuint boundFbo = ~0u, boundProg = ~0u, boundVao = ~0u;
    GLsizei vpW = -1, vpH = -1;
    GLint scX = -1, scY = -1;
    GLsizei scW = -1, scH = -1;
    int scOn = -1;
    int depthOn = -1, depthMaskOn = -1;
    GLenum depthFuncVal = 0;
    int polyOffsetOn = -1;
    int blendOn = -1;
    GLenum blendEqRgb = 0, blendEqA = 0, blendSrcRgb = 0, blendDstRgb = 0, blendSrcA = 0, blendDstA = 0;
    uint8_t colorMaskBits = 0xFFu;
    uint32_t activeTexUnit = ~0u;
    GLuint boundTex2D[8] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};

    struct UniformCache
    {
        bool valid = false;
        float invW = -1.0f, invH = -1.0f;
        int tme = -1, fst = -1, iip = -1, tfx = -1, tcc = -1;
        int ate = -1, atst = -1, aref = -1, pass = -1, failTint = -1;
        int indexed = -1, linear = -1, aniso = -1, spriteUpscale = -1, wrap[4] = {-1, -1, -1, -1};
        int zTex = -1, rtTex24 = -1, reinterp = -1, aem = -1;
        float zMax = -1.0f, ta0 = -1.0f, ta1 = -1.0f;
        float texDimW = -1.0f, texDimH = -1.0f, texSizeW = -1.0f, texSizeH = -1.0f, rtHalfOffset = -1.0f;
        int date = -1, datm = -1, swBlend = -1, colClamp = -1, pabe = -1, fba = -1;
        int abcd[4] = {-1, -1, -1, -1};
        float fix = -1.0f;
        int zAlias = -1, zAliasWrite = -1;
        float zAliasMax = -1.0f;
    } uCache, fastUCache;
    UniformCache *activeUCache = &uCache;
    std::vector<HwVertex> flippedZBuf;
    struct TexParamCache { GLint minF = 0, magF = 0, wrapS = 0, wrapT = 0; float aniso = 1.0f; };
    std::vector<TexParamCache> texParamById;

    void forgetTexture(GLuint texId)
    {
        if (!texId)
            return;
        for (GLuint &b : boundTex2D)
            if (b == texId)
                b = ~0u;
        if (texId < texParamById.size())
            texParamById[texId] = {};
        mippedReplacements.erase(texId);
    }

    void applyTexParamsById(GLuint texId, GLint minF, GLint magF, GLint ws, GLint wt, float aniso = 1.0f)
    {
        const Api &g = gl();
        const float clampedAniso = (g.TexParameterf && maxHwAniso > 1.0f) ? std::clamp(aniso, 1.0f, maxHwAniso) : 1.0f;
        if (!stateCacheOn)
        {
            g.TexParameteri(kTexture2D, kTextureMinFilter, minF);
            g.TexParameteri(kTexture2D, kTextureMagFilter, magF);
            g.TexParameteri(kTexture2D, kTextureWrapS, ws);
            g.TexParameteri(kTexture2D, kTextureWrapT, wt);
            if (g.TexParameterf && maxHwAniso > 1.0f)
                g.TexParameterf(kTexture2D, kTextureMaxAnisotropyExt, clampedAniso);
            return;
        }
        if (texId >= texParamById.size())
            texParamById.resize(static_cast<size_t>(texId) + 64u);
        TexParamCache &c = texParamById[texId];
        applyTexFilter(minF, magF, c.minF, c.magF);
        applyTexWrap(ws, wt, c.wrapS, c.wrapT);
        if (gl().TexParameterf && maxHwAniso > 1.0f && std::fabs(c.aniso - clampedAniso) > 0.01f)
        {
            c.aniso = clampedAniso;
            gl().TexParameterf(kTexture2D, kTextureMaxAnisotropyExt, clampedAniso);
        }
    }

    void applyTexFilterById(GLuint texId, GLint minF, GLint magF)
    {
        if (!stateCacheOn)
        {
            const Api &g = gl();
            g.TexParameteri(kTexture2D, kTextureMinFilter, minF);
            g.TexParameteri(kTexture2D, kTextureMagFilter, magF);
            return;
        }
        if (texId >= texParamById.size())
            texParamById.resize(static_cast<size_t>(texId) + 64u);
        TexParamCache &c = texParamById[texId];
        applyTexFilter(minF, magF, c.minF, c.magF);
    }

    struct Cost
    {
        bool on = std::getenv("GOW_GS_COST") != nullptr;
        uint64_t submitTicks = 0, submits = 0;
        uint64_t compareTicks = 0, compares = 0, stateFlushes = 0;
        uint64_t flushTicks = 0, flushes = 0;
        uint64_t pre = 0, uni = 0, tex = 0, vert = 0, draw = 0, post = 0, ones = 0, oneTicks = 0;
        uint64_t preTgt = 0, preFbo = 0, preState = 0, texLookup = 0, texBind = 0;
        std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    } cost;

    static inline uint64_t costTicks()
    {
#if defined(_M_X64) || defined(__x86_64__)
        return __rdtsc();
#else
        return 0u;
#endif
    }

    void invalidateGlState()
    {
        boundFbo = ~0u;
        boundProg = ~0u;
        boundVao = ~0u;
        vpW = -1; vpH = -1;
        scX = -1; scY = -1; scW = -1; scH = -1;
        scOn = -1;
        depthOn = -1; depthMaskOn = -1; depthFuncVal = 0;
        polyOffsetOn = -1;
        blendOn = -1;
        blendEqRgb = blendEqA = blendSrcRgb = blendDstRgb = blendSrcA = blendDstA = 0;
        colorMaskBits = 0xFFu;
        activeTexUnit = ~0u;
        for (GLuint &id : boundTex2D)
            id = ~0u;
        uCache.valid = false;
        fastUCache.valid = false;
    }

    void bindFbo(GLuint fbo)
    {
        if (stateCacheOn && boundFbo == fbo)
            return;
        boundFbo = fbo;
        gl().BindFramebuffer(kFramebuffer, fbo);
    }

    void useProgram(GLuint p)
    {
        if (stateCacheOn && boundProg == p)
            return;
        boundProg = p;
        gl().UseProgram(p);
    }

    void bindVao(GLuint v)
    {
        if (stateCacheOn && boundVao == v)
            return;
        boundVao = v;
        gl().BindVertexArray(v);
    }

    void setViewport(GLsizei w, GLsizei h)
    {
        if (stateCacheOn && w == vpW && h == vpH)
            return;
        vpW = w; vpH = h;
        gl().Viewport(0, 0, w, h);
    }

    void setScissorRect(GLint x, GLint y, GLsizei w, GLsizei h)
    {
        if (stateCacheOn && x == scX && y == scY && w == scW && h == scH)
            return;
        scX = x; scY = y; scW = w; scH = h;
        gl().Scissor(x, y, w, h);
    }

    void setScissorTest(bool on)
    {
        const int v = on ? 1 : 0;
        if (stateCacheOn && v == scOn)
            return;
        scOn = v;
        if (on) gl().Enable(kScissorTest); else gl().Disable(kScissorTest);
    }

    void setDepthTest(bool on)
    {
        const int v = on ? 1 : 0;
        if (stateCacheOn && v == depthOn)
            return;
        depthOn = v;
        if (on) gl().Enable(kDepthTest); else gl().Disable(kDepthTest);
    }

    void setDepthMask(bool on)
    {
        const int v = on ? 1 : 0;
        if (stateCacheOn && v == depthMaskOn)
            return;
        depthMaskOn = v;
        gl().DepthMask(on ? kTrue : kFalse);
    }

    void setDepthFunc(GLenum fn)
    {
        if (stateCacheOn && depthFuncVal == fn)
            return;
        depthFuncVal = fn;
        gl().DepthFunc(fn);
    }

    void setPolygonOffsetFill(bool on, float factor = 0.0f, float units = 0.0f)
    {
        const Api &g = gl();
        const int v = on ? 1 : 0;
        if (!stateCacheOn || polyOffsetOn != v)
        {
            polyOffsetOn = v;
            if (on) g.Enable(kPolygonOffsetFill); else g.Disable(kPolygonOffsetFill);
        }
        if (on && g.PolygonOffset)
        {
            g.PolygonOffset(factor, units);
        }
    }

    void setColorMask(bool r, bool g, bool b, bool a)
    {
        const uint8_t bits = (r ? 1u : 0u) | (g ? 2u : 0u) | (b ? 4u : 0u) | (a ? 8u : 0u);
        if (stateCacheOn && colorMaskBits == bits)
            return;
        colorMaskBits = bits;
        gl().ColorMask(r ? kTrue : kFalse, g ? kTrue : kFalse, b ? kTrue : kFalse, a ? kTrue : kFalse);
    }

    void setBlendOff()
    {
        if (stateCacheOn && blendOn == 0)
            return;
        blendOn = 0;
        gl().Disable(kBlend);
    }

    void setBlendFuncEq(GLenum eqRgb, GLenum eqA, GLenum sRgb, GLenum dRgb, GLenum sA, GLenum dA)
    {
        const Api &g = gl();
        if (!stateCacheOn || blendOn != 1)
        {
            blendOn = 1;
            g.Enable(kBlend);
        }
        if (!stateCacheOn || eqRgb != blendEqRgb || eqA != blendEqA)
        {
            blendEqRgb = eqRgb; blendEqA = eqA;
            g.BlendEquationSeparate(eqRgb, eqA);
        }
        if (!stateCacheOn || sRgb != blendSrcRgb || dRgb != blendDstRgb || sA != blendSrcA || dA != blendDstA)
        {
            blendSrcRgb = sRgb; blendDstRgb = dRgb; blendSrcA = sA; blendDstA = dA;
            g.BlendFuncSeparate(sRgb, dRgb, sA, dA);
        }
    }

    void bindTex2D(uint32_t unit, GLuint texId)
    {
        const Api &g = gl();
        if (!stateCacheOn || activeTexUnit != unit)
        {
            activeTexUnit = unit;
            g.ActiveTexture(kTexture0 + unit);
        }
        if (!stateCacheOn || boundTex2D[unit] != texId)
        {
            boundTex2D[unit] = texId;
            g.BindTexture(kTexture2D, texId);
        }
    }

    void applyTexFilter(GLint minF, GLint magF, GLint &cMin, GLint &cMag)
    {
        const Api &g = gl();
        if (!stateCacheOn || cMin != minF)
        {
            cMin = minF;
            g.TexParameteri(kTexture2D, kTextureMinFilter, minF);
        }
        if (!stateCacheOn || cMag != magF)
        {
            cMag = magF;
            g.TexParameteri(kTexture2D, kTextureMagFilter, magF);
        }
    }

    void applyTexWrap(GLint ws, GLint wt, GLint &cWS, GLint &cWT)
    {
        const Api &g = gl();
        if (!stateCacheOn || cWS != ws)
        {
            cWS = ws;
            g.TexParameteri(kTexture2D, kTextureWrapS, ws);
        }
        if (!stateCacheOn || cWT != wt)
        {
            cWT = wt;
            g.TexParameteri(kTexture2D, kTextureWrapT, wt);
        }
    }

    void uSet1i(GLint loc, int &cached, int val)
    {
        if (loc < 0)
            return;
        if (stateCacheOn && activeUCache->valid && cached == val)
            return;
        cached = val;
        gl().Uniform1i(loc, val);
    }

    void uSet1f(GLint loc, float &cached, float val)
    {
        if (loc < 0)
            return;
        if (stateCacheOn && activeUCache->valid && cached == val)
            return;
        cached = val;
        gl().Uniform1f(loc, val);
    }

    void uSet2f(GLint loc, float &c0, float &c1, float v0, float v1)
    {
        if (loc < 0)
            return;
        if (stateCacheOn && activeUCache->valid && c0 == v0 && c1 == v1)
            return;
        c0 = v0; c1 = v1;
        gl().Uniform2f(loc, v0, v1);
    }

    void uSet4i(GLint loc, int (&c)[4], int v0, int v1, int v2, int v3)
    {
        if (loc < 0)
            return;
        if (stateCacheOn && activeUCache->valid && c[0] == v0 && c[1] == v1 && c[2] == v2 && c[3] == v3)
            return;
        c[0] = v0; c[1] = v1; c[2] = v2; c[3] = v3;
        gl().Uniform4i(loc, v0, v1, v2, v3);
    }
    std::vector<HwVertex> pending;
    // the previous sprite of the pending batch (strip seams: see the sprite path in draw)
    struct SpriteEdges
    {
        float xs[2], ys[2], us[2], vs[2]; // corners: texel coordinates us/vs at screen edges xs/ys
    };
    struct LastSprite
    {
        SpriteEdges edges{};
        size_t end = 0;           // pending.size() right after it
        uint64_t batch = ~0ull;   // batchSerial when it was added
    } lastSprite;
    uint64_t batchSerial = 0; // counts flushes of the pending batch

    // Opens the clamp on the side two consecutive sprites share when the texture continues across it: same extent and
    // texel range along the seam, touching screen edges, equal texel coordinate at the seam.
    static void openSharedSide(const SpriteEdges &prev, const SpriteEdges &cur, HwVertex *prevVertices, float &cu0, float &cu1,
                               float &cv0, float &cv1)
    {
        const auto same = [](const float a[2], const float b[2], float tol)
        {
            return std::fabs(std::min(a[0], a[1]) - std::min(b[0], b[1])) <= tol &&
                   std::fabs(std::max(a[0], a[1]) - std::max(b[0], b[1])) <= tol;
        };
        constexpr float kXyTol = 1.0f / 64.0f, kUvTol = 1.0f / 32.0f;
        // along one axis: p/c = screen edges, pt/ct = texel coordinates at them; returns the edge index of each sprite
        const auto seam = [&](const float p[2], const float pt[2], const float c[2], const float ct[2], int &ip, int &ic)
        {
            for (ip = 0; ip < 2; ++ip)
                for (ic = 0; ic < 2; ++ic)
                    if (std::fabs(p[ip] - c[ic]) <= kXyTol && std::fabs(pt[ip] - ct[ic]) <= kUvTol &&
                        // the two sprites lie on opposite sides of the seam
                        (p[1 - ip] - p[ip]) * (c[1 - ic] - c[ic]) < 0.0f)
                        return true;
            return false;
        };
        int ip = 0, ic = 0;
        if (same(prev.ys, cur.ys, kXyTol) && same(prev.vs, cur.vs, kUvTol) && seam(prev.xs, prev.us, cur.xs, cur.us, ip, ic))
        {
            const bool prevHigh = prev.us[ip] > prev.us[1 - ip], curHigh = cur.us[ic] > cur.us[1 - ic];
            for (int i = 0; i < 6; ++i)
                (prevHigh ? prevVertices[i].cu1 : prevVertices[i].cu0) = prevHigh ? 1e30f : -1e30f;
            (curHigh ? cu1 : cu0) = curHigh ? 1e30f : -1e30f;
        }
        else if (same(prev.xs, cur.xs, kXyTol) && same(prev.us, cur.us, kUvTol) && seam(prev.ys, prev.vs, cur.ys, cur.vs, ip, ic))
        {
            const bool prevHigh = prev.vs[ip] > prev.vs[1 - ip], curHigh = cur.vs[ic] > cur.vs[1 - ic];
            for (int i = 0; i < 6; ++i)
                (prevHigh ? prevVertices[i].cv1 : prevVertices[i].cv0) = prevHigh ? 1e30f : -1e30f;
            (curHigh ? cv1 : cv0) = curHigh ? 1e30f : -1e30f;
        }
    }
    GSDrawState pendingState{};
    bool havePending = false;
    double firstRawZ = 0.0;

    std::unordered_map<uint64_t, Texture> textures;
    static constexpr uint64_t kTextureBudget = 128u * 1024u * 1024u;
    uint64_t textureBytes = 0, textureEvictions = 0, textureReuses = 0;
    struct ContentTexEntry
    {
        GLuint id = 0;
        uint64_t lastUse = 0;
        uint64_t pixelHash = 0;
    };
    std::unordered_map<uint64_t, ContentTexEntry> indexContentCache;

    ps2x::tex_repl::TextureReplacementManager replacements;
    basara::gl_text::TextRenderer basaraTextGl;
    bool frameSawTextMarkers = false;
    uint32_t lastPresentedFieldH = 224u;
    struct ReplacementGlTex
    {
        GLuint id = 0;
        uint32_t width = 0, height = 0;
        uint64_t allocatedBytes = 0, lastUse = 0;
    };
    std::unordered_map<ps2x::tex_repl::TexReplKey, ReplacementGlTex, ps2x::tex_repl::TexReplKeyHasher> replacementGlCache;
    std::unordered_set<ps2x::tex_repl::TexReplKey, ps2x::tex_repl::TexReplKeyHasher> replacementMissCache;
    uint64_t replTextureBytes = 0;
    static constexpr uint64_t kReplTextureBudget = 512u * 1024u * 1024u;
    uint32_t replUploadsThisFrame = 0;
    uint64_t replUploadBytesThisFrame = 0;
    static constexpr uint32_t kMaxReplUploadsPerFrame = 6u;
    static constexpr uint64_t kMaxReplUploadBytesPerFrame = 12u * 1024u * 1024u;
    uint64_t lastReplReloadSeq = ~0ull;
    bool lastDumpSetting = false;
    bool lastReplaceSetting = false;

    void clearReplacementGlTextures()
    {
        if (initialized)
        {
            const Api &g = gl();
            for (auto &kv : replacementGlCache)
            {
                if (kv.second.id)
                {
                    forgetTexture(kv.second.id);
                    g.DeleteTextures(1, &kv.second.id);
                }
            }
        }
        replacementGlCache.clear();
        replacementMissCache.clear();
        replTextureBytes = 0;
    }

    struct Decoded3dTexEntry
    {
        GLuint id = 0;
        uint32_t width = 0, height = 0;
        uint64_t allocatedBytes = 0, lastUse = 0;
        bool hasMipmaps = false;
    };
    std::unordered_map<uint64_t, Decoded3dTexEntry> decoded3dMipCache;
    uint64_t decoded3dMipBytes = 0;
    static constexpr uint64_t kDecoded3dMipBudget = 128u * 1024u * 1024u;

    void clearDecoded3dMipCache()
    {
        if (initialized)
        {
            const Api &g = gl();
            for (auto &kv : decoded3dMipCache)
            {
                if (kv.second.id)
                {
                    forgetTexture(kv.second.id);
                    g.DeleteTextures(1, &kv.second.id);
                }
            }
        }
        decoded3dMipCache.clear();
        decoded3dMipBytes = 0;
    }

    GLuint resolveDecoded3dMipTex(const GSDrawState &s, const Texture &tex, const uint32_t *palColors, uint64_t palRgbaHash, bool cutoutAlpha, bool needMips)
    {
        if (!vram || !palColors || tex.width == 0u || tex.height == 0u)
            return 0u;
        uint64_t key = tex.pixelHash ^ (palRgbaHash * 0x9E3779B97F4A7C15ull);
        key ^= (static_cast<uint64_t>(tex.width) | (static_cast<uint64_t>(tex.height) << 16u) |
                (cutoutAlpha ? (1ull << 32u) : 0ull)) * 0xBF58476D1CE4E5B9ull;
        if (auto it = decoded3dMipCache.find(key); it != decoded3dMipCache.end() && it->second.id != 0u)
        {
            it->second.lastUse = ++useCounter;
            if (needMips && !it->second.hasMipmaps && gl().GenerateMipmap != nullptr)
            {
                bindTex2D(0u, it->second.id);
                gl().GenerateMipmap(kTexture2D);
                it->second.hasMipmaps = true;
            }
            return it->second.id;
        }

        const uint32_t w = tex.width, h = tex.height;
        const GSTex0Reg &t = s.context.tex0;
        std::vector<uint8_t> idxRow(w);
        std::vector<uint32_t> rgba(static_cast<size_t>(w) * h);
        for (uint32_t y = 0; y < h; ++y)
        {
            GSMem::ReadIndexRun(vram, t.psm, t.tbp0, t.tbw, 0u, y, w, idxRow.data());
            uint32_t *dst = rgba.data() + static_cast<size_t>(y) * w;
            for (uint32_t x = 0; x < w; ++x)
                dst[x] = palColors[idxRow[x]];
        }
        if (cutoutAlpha && w >= 2u && h >= 2u)
        {
            for (uint32_t y = 0; y < h; ++y)
            {
                for (uint32_t x = 0; x < w; ++x)
                {
                    uint32_t &px = rgba[static_cast<size_t>(y) * w + x];
                    if ((px >> 24) != 0u)
                        continue;
                    uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
                    const int dx[4] = {-1, 1, 0, 0}, dy[4] = {0, 0, -1, 1};
                    for (int k = 0; k < 4; ++k)
                    {
                        const int nx = static_cast<int>(x) + dx[k];
                        const int ny = static_cast<int>(y) + dy[k];
                        if (nx >= 0 && nx < static_cast<int>(w) && ny >= 0 && ny < static_cast<int>(h))
                        {
                            const uint32_t nb = rgba[static_cast<size_t>(ny) * w + static_cast<size_t>(nx)];
                            if ((nb >> 24) != 0u)
                            {
                                sr += nb & 0xFFu;
                                sg += (nb >> 8) & 0xFFu;
                                sb += (nb >> 16) & 0xFFu;
                                ++cnt;
                            }
                        }
                    }
                    if (cnt > 0u)
                        px = (sr / cnt) | ((sg / cnt) << 8u) | ((sb / cnt) << 16u);
                }
            }
        }

        const Api &g = gl();
        const uint64_t incoming = static_cast<uint64_t>(w) * h * 4u;
        while (decoded3dMipBytes + incoming > kDecoded3dMipBudget && !decoded3dMipCache.empty())
        {
            auto oldest = decoded3dMipCache.begin();
            for (auto it = decoded3dMipCache.begin(); it != decoded3dMipCache.end(); ++it)
                if (it->second.lastUse < oldest->second.lastUse)
                    oldest = it;
            decoded3dMipBytes -= oldest->second.allocatedBytes;
            if (oldest->second.id)
            {
                forgetTexture(oldest->second.id);
                g.DeleteTextures(1, &oldest->second.id);
            }
            decoded3dMipCache.erase(oldest);
        }

        Decoded3dTexEntry &entry = decoded3dMipCache[key];
        g.GenTextures(1, &entry.id);
        forgetTexture(entry.id);
        bindTex2D(0u, entry.id);
        g.PixelStorei(kUnpackAlignment, 4);
        g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, kRgba, kUnsignedByte, rgba.data());
        if (needMips && g.GenerateMipmap)
        {
            g.GenerateMipmap(kTexture2D);
            entry.hasMipmaps = true;
        }
        entry.width = w;
        entry.height = h;
        entry.allocatedBytes = incoming;
        entry.lastUse = ++useCounter;
        decoded3dMipBytes += incoming;
        return entry.id;
    }

    // ---- Post-Processing FBOs (SSAO + Dual-Kawase HDR Bloom + ACES/Filmic Tonemap) ------------------------------
    GLuint ssaoProg = 0, ssaoBlurProg = 0, ssaoCompProg = 0;
    GLint locSsaoDepth = -1, locSsaoInvAo = -1, locSsaoDepthTexel = -1, locSsaoUvScale = -1, locSsaoStepUv = -1, locSsaoSamples = -1;
    GLint locSsaoBlurAo = -1, locSsaoBlurDepth = -1, locSsaoBlurInvAo = -1, locSsaoBlurUvScale = -1;
    GLint locSsaoCompAo = -1, locSsaoCompInvRt = -1;
    GLuint ssaoRawFbo = 0, ssaoRawTex = 0, ssaoBlurFbo = 0, ssaoBlurTex = 0;
    uint32_t ssaoW = 0, ssaoH = 0;

    GLuint bloomBrightProg = 0, kawaseDownProg = 0, kawaseUpProg = 0, hdrCompProg = 0;
    GLint locBrightSrc = -1, locBrightInvDst = -1, locBrightVfx = -1;
    GLint locKDownSrc = -1, locKDownHalf = -1, locKDownInvDst = -1;
    GLint locKUpSrc = -1, locKUpHalf = -1, locKUpInvDst = -1, locKUpWeight = -1;
    GLint locHdrScene = -1, locHdrBloom = -1, locHdrDepth = -1, locHdrInvRt = -1;
    GLint locHdrDepthInv = -1, locHdrDepthUv = -1, locHdrUseBloom = -1, locHdrBloomStr = -1, locHdrTonemap = -1;
    GLint locHdrFogCol = -1, locHdrFogRng = -1, locHdrR2Fx = -1;
    GLuint bloomFbo[3] = {}, bloomTex[3] = {};
    uint32_t bloomW[3] = {}, bloomH[3] = {};
    GLuint hdrCopyFbo = 0, hdrCopyTex = 0;
    uint32_t hdrCopyW = 0, hdrCopyH = 0;

    void activeRtGlBounds(const RenderTarget &rt, uint32_t &outW, uint32_t &outH) const
    {
        const uint32_t fieldH = (lastPresentedFieldH > 260u) ? 448u : 224u;
        const uint32_t pxW = std::clamp(rt.usedW > 64u ? rt.usedW : rt.pxW, 1u, rt.pxW);
        const uint32_t pxH = std::clamp(std::min(rt.pxH, std::max(rt.usedH, fieldH)), 1u, rt.pxH);
        outW = std::clamp(static_cast<uint32_t>(std::ceil(static_cast<float>(pxW) * rt.targetScale)), 1u, rt.glW);
        outH = std::clamp(static_cast<uint32_t>(std::ceil(static_cast<float>(pxH) * rt.targetScale)), 1u, rt.glH);
    }

    void destroyPostFxResources()
    {
        if (!initialized)
            return;
        const Api &g = gl();
        const auto delTex = [&](GLuint &tex) {
            if (tex) { forgetTexture(tex); g.DeleteTextures(1, &tex); tex = 0; }
        };
        const auto delFbo = [&](GLuint &fbo) {
            if (fbo) { if (boundFbo == fbo) boundFbo = ~0u; g.DeleteFramebuffers(1, &fbo); fbo = 0; }
        };
        delFbo(ssaoRawFbo); delTex(ssaoRawTex);
        delFbo(ssaoBlurFbo); delTex(ssaoBlurTex);
        ssaoW = ssaoH = 0;
        for (int i = 0; i < 3; ++i)
        {
            delFbo(bloomFbo[i]);
            delTex(bloomTex[i]);
            bloomW[i] = bloomH[i] = 0;
        }
        delFbo(hdrCopyFbo);
        delTex(hdrCopyTex);
        hdrCopyW = hdrCopyH = 0;
    }

    bool ensureSsaoResources(uint32_t activeW, uint32_t activeH)
    {
        if (!presentVao)
            return false;
        const Api &g = gl();
        if (!ssaoProg)
        {
            if (!loadOrCompileProgram("ssao", {kPresentVs}, {kSsaoFs}, ssaoProg))
                return false;
            locSsaoDepth = g.GetUniformLocation(ssaoProg, "uDepth");
            locSsaoInvAo = g.GetUniformLocation(ssaoProg, "uInvAoSize");
            locSsaoDepthTexel = g.GetUniformLocation(ssaoProg, "uDepthTexel");
            locSsaoUvScale = g.GetUniformLocation(ssaoProg, "uUvScale");
            locSsaoStepUv = g.GetUniformLocation(ssaoProg, "uStepUv");
            locSsaoSamples = g.GetUniformLocation(ssaoProg, "uSamples");
        }
        if (!ssaoBlurProg)
        {
            if (!loadOrCompileProgram("ssao_blur", {kPresentVs}, {kSsaoBlurFs}, ssaoBlurProg))
                return false;
            locSsaoBlurAo = g.GetUniformLocation(ssaoBlurProg, "uAo");
            locSsaoBlurDepth = g.GetUniformLocation(ssaoBlurProg, "uDepth");
            locSsaoBlurInvAo = g.GetUniformLocation(ssaoBlurProg, "uInvAoSize");
            locSsaoBlurUvScale = g.GetUniformLocation(ssaoBlurProg, "uUvScale");
        }
        if (!ssaoCompProg)
        {
            if (!loadOrCompileProgram("ssao_comp", {kPresentVs}, {kSsaoCompFs}, ssaoCompProg))
                return false;
            locSsaoCompAo = g.GetUniformLocation(ssaoCompProg, "uAo");
            locSsaoCompInvRt = g.GetUniformLocation(ssaoCompProg, "uInvRtSize");
        }
        uint32_t wantW = std::max<uint32_t>(1u, activeW / 2u);
        uint32_t wantH = std::max<uint32_t>(1u, activeH / 2u);
        if (wantW > 960u || wantH > 540u)
        {
            const float shrink = std::min(960.0f / static_cast<float>(wantW), 540.0f / static_cast<float>(wantH));
            wantW = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(static_cast<float>(wantW) * shrink)));
            wantH = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(static_cast<float>(wantH) * shrink)));
        }
        if (!ssaoRawFbo || ssaoW != wantW || ssaoH != wantH)
        {
            const auto mk = [&](GLuint &fbo, GLuint &tex) {
                if (tex) { forgetTexture(tex); g.DeleteTextures(1, &tex); }
                if (!fbo) g.GenFramebuffers(1, &fbo);
                g.GenTextures(1, &tex);
                forgetTexture(tex);
                bindTex2D(0u, tex);
                g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kR8), static_cast<GLsizei>(wantW), static_cast<GLsizei>(wantH), 0, kRed, kUnsignedByte, nullptr);
                applyTexParamsById(tex, kLinear, kLinear, kClampToEdge, kClampToEdge);
                bindFbo(fbo);
                g.FramebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, tex, 0);
            };
            mk(ssaoRawFbo, ssaoRawTex);
            mk(ssaoBlurFbo, ssaoBlurTex);
            ssaoW = wantW;
            ssaoH = wantH;
            invalidateGlState();
        }
        return true;
    }

    void applySsaoIfNeeded(RenderTarget &rt)
    {
        const int mode = basara::settings::ssao();
        if (mode <= 0 || !rt.has3dDepth || rt.ssaoApplied || !rt.depth || !rt.fbo)
            return;
        // Skip SSAO on auxiliary offscreen buffers (fbw<8) and 1x native targets (<960px wide)
        // where half-res depth-normal derivatives cause coarse blotchy/flicker artifacts.
        if (rt.glW < 960u || rt.glH < 400u)
            return;
        rt.ssaoApplied = true;
        uint32_t activeW = rt.glW, activeH = rt.glH;
        activeRtGlBounds(rt, activeW, activeH);
        if (!ensureSsaoResources(activeW, activeH))
            return;
        const float uvScaleX = static_cast<float>(activeW) / static_cast<float>(rt.glW);
        const float uvScaleY = static_cast<float>(activeH) / static_cast<float>(rt.glH);
        const Api &g = gl();
        setScissorTest(false);
        setDepthTest(false);
        setDepthMask(false);
        setBlendOff();
        setColorMask(true, true, true, true);
        bindVao(presentVao);

        // Pass 1: capped half-res SSAO over active region from reverse-Z depth buffer
        bindFbo(ssaoRawFbo);
        setViewport(ssaoW, ssaoH);
        useProgram(ssaoProg);
        bindTex2D(0u, rt.depth);
        applyTexParamsById(rt.depth, kNearest, kNearest, kClampToEdge, kClampToEdge);
        g.Uniform1i(locSsaoDepth, 0);
        g.Uniform2f(locSsaoInvAo, 1.0f / static_cast<float>(ssaoW), 1.0f / static_cast<float>(ssaoH));
        g.Uniform2f(locSsaoDepthTexel, 1.0f / static_cast<float>(rt.glW), 1.0f / static_cast<float>(rt.glH));
        g.Uniform2f(locSsaoUvScale, uvScaleX, uvScaleY);
        g.Uniform2f(locSsaoStepUv, uvScaleX / 1024.0f, uvScaleY / 448.0f);
        g.Uniform1i(locSsaoSamples, mode >= 2 ? 16 : 8);
        g.DrawArrays(kTriangles, 0, 3);

        // Pass 2: fast 3x3 depth-aware bilateral blur
        bindFbo(ssaoBlurFbo);
        setViewport(ssaoW, ssaoH);
        useProgram(ssaoBlurProg);
        bindTex2D(0u, ssaoRawTex);
        bindTex2D(1u, rt.depth);
        g.Uniform1i(locSsaoBlurAo, 0);
        g.Uniform1i(locSsaoBlurDepth, 1);
        g.Uniform2f(locSsaoBlurInvAo, 1.0f / static_cast<float>(ssaoW), 1.0f / static_cast<float>(ssaoH));
        g.Uniform2f(locSsaoBlurUvScale, uvScaleX, uvScaleY);
        g.DrawArrays(kTriangles, 0, 3);

        // Pass 3: multiply onto active region of rt.color (preserving alpha channel)
        bindFbo(rt.fbo);
        setViewport(rt.glW, rt.glH);
        setScissorTest(true);
        setScissorRect(0, 0, static_cast<GLsizei>(activeW), static_cast<GLsizei>(activeH));
        setColorMask(true, true, true, false);
        setBlendFuncEq(kFuncAdd, kFuncAdd, kDstColor, kZero, kZero, kOne);
        useProgram(ssaoCompProg);
        bindTex2D(0u, ssaoBlurTex);
        g.Uniform1i(locSsaoCompAo, 0);
        g.Uniform2f(locSsaoCompInvRt, 1.0f / static_cast<float>(activeW), 1.0f / static_cast<float>(activeH));
        g.DrawArrays(kTriangles, 0, 3);
        setScissorTest(false);

        setColorMask(true, true, true, true);
        setBlendOff();
        bindVao(vao);
        g.BindBuffer(kArrayBuffer, vbo);
        useProgram(program);
        invalidateGlState();
        uCache.valid = false;
        fastUCache.valid = false;
    }

    bool ensureBloomResources(uint32_t activeW, uint32_t activeH)
    {
        if (!presentVao)
            return false;
        const Api &g = gl();
        if (!bloomBrightProg)
        {
            if (!loadOrCompileProgram("bloom_bright", {kPresentVs}, {kBloomBrightFs}, bloomBrightProg))
                return false;
            locBrightSrc = g.GetUniformLocation(bloomBrightProg, "uSrc");
            locBrightInvDst = g.GetUniformLocation(bloomBrightProg, "uInvDstSize");
            locBrightVfx = g.GetUniformLocation(bloomBrightProg, "uVfxBoost");
        }
        if (!kawaseDownProg)
        {
            if (!loadOrCompileProgram("kawase_down", {kPresentVs}, {kKawaseDownFs}, kawaseDownProg))
                return false;
            locKDownSrc = g.GetUniformLocation(kawaseDownProg, "uSrc");
            locKDownHalf = g.GetUniformLocation(kawaseDownProg, "uHalfTexel");
            locKDownInvDst = g.GetUniformLocation(kawaseDownProg, "uInvDstSize");
        }
        if (!kawaseUpProg)
        {
            if (!loadOrCompileProgram("kawase_up", {kPresentVs}, {kKawaseUpFs}, kawaseUpProg))
                return false;
            locKUpSrc = g.GetUniformLocation(kawaseUpProg, "uSrc");
            locKUpHalf = g.GetUniformLocation(kawaseUpProg, "uHalfTexel");
            locKUpInvDst = g.GetUniformLocation(kawaseUpProg, "uInvDstSize");
            locKUpWeight = g.GetUniformLocation(kawaseUpProg, "uWeight");
        }
        if (!hdrCompProg)
        {
            if (!loadOrCompileProgram("hdr_comp_v4", {kPresentVs}, {kHdrCompFs}, hdrCompProg))
                return false;
            locHdrScene = g.GetUniformLocation(hdrCompProg, "uScene");
            locHdrBloom = g.GetUniformLocation(hdrCompProg, "uBloom");
            locHdrDepth = g.GetUniformLocation(hdrCompProg, "uDepth");
            locHdrInvRt = g.GetUniformLocation(hdrCompProg, "uInvRtSize");
            locHdrDepthInv = g.GetUniformLocation(hdrCompProg, "uDepthInvSize");
            locHdrDepthUv = g.GetUniformLocation(hdrCompProg, "uDepthUvScale");
            locHdrUseBloom = g.GetUniformLocation(hdrCompProg, "uUseBloom");
            locHdrBloomStr = g.GetUniformLocation(hdrCompProg, "uBloomStrength");
            locHdrTonemap = g.GetUniformLocation(hdrCompProg, "uTonemap");
            locHdrFogCol = g.GetUniformLocation(hdrCompProg, "uFogColor");
            locHdrFogRng = g.GetUniformLocation(hdrCompProg, "uFogRange");
            locHdrR2Fx = g.GetUniformLocation(hdrCompProg, "uR2Fx");
        }

        uint32_t w0 = std::max<uint32_t>(1u, activeW / 2u);
        uint32_t h0 = std::max<uint32_t>(1u, activeH / 2u);
        if (w0 > 960u || h0 > 540u)
        {
            const float shrink = std::min(960.0f / static_cast<float>(w0), 540.0f / static_cast<float>(h0));
            w0 = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(static_cast<float>(w0) * shrink)));
            h0 = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(static_cast<float>(h0) * shrink)));
        }
        if (!bloomFbo[0] || bloomW[0] != w0 || bloomH[0] != h0)
        {
            for (int i = 0; i < 3; ++i)
            {
                const uint32_t wi = std::max<uint32_t>(1u, w0 >> i);
                const uint32_t hi = std::max<uint32_t>(1u, h0 >> i);
                if (bloomTex[i]) { forgetTexture(bloomTex[i]); g.DeleteTextures(1, &bloomTex[i]); }
                if (!bloomFbo[i]) g.GenFramebuffers(1, &bloomFbo[i]);
                g.GenTextures(1, &bloomTex[i]);
                forgetTexture(bloomTex[i]);
                bindTex2D(0u, bloomTex[i]);
                g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba16F), static_cast<GLsizei>(wi), static_cast<GLsizei>(hi), 0, kRgba, kHalfFloat, nullptr);
                applyTexParamsById(bloomTex[i], kLinear, kLinear, kClampToEdge, kClampToEdge);
                bindFbo(bloomFbo[i]);
                g.FramebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, bloomTex[i], 0);
                if (g.CheckFramebufferStatus(kFramebuffer) != kFramebufferComplete)
                {
                    g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), static_cast<GLsizei>(wi), static_cast<GLsizei>(hi), 0, kRgba, kUnsignedByte, nullptr);
                    g.FramebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, bloomTex[i], 0);
                }
                bloomW[i] = wi;
                bloomH[i] = hi;
            }
            invalidateGlState();
        }
        if (!hdrCopyFbo || hdrCopyW != activeW || hdrCopyH != activeH)
        {
            if (hdrCopyTex) { forgetTexture(hdrCopyTex); g.DeleteTextures(1, &hdrCopyTex); }
            if (!hdrCopyFbo) g.GenFramebuffers(1, &hdrCopyFbo);
            g.GenTextures(1, &hdrCopyTex);
            forgetTexture(hdrCopyTex);
            bindTex2D(0u, hdrCopyTex);
            g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), static_cast<GLsizei>(activeW), static_cast<GLsizei>(activeH), 0, kRgba, kUnsignedByte, nullptr);
            applyTexParamsById(hdrCopyTex, kLinear, kLinear, kClampToEdge, kClampToEdge);
            bindFbo(hdrCopyFbo);
            g.FramebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, hdrCopyTex, 0);
            hdrCopyW = activeW;
            hdrCopyH = activeH;
            invalidateGlState();
        }
        return true;
    }

    static void computeStageFogPreset(uint32_t stageId,
                                      bool inBattle,
                                      int fogMode,
                                      float &r,
                                      float &g,
                                      float &b,
                                      float &dens,
                                      float &nearL,
                                      float &farL,
                                      float &maxOp)
    {
        // Default crisp atmospheric mist (menus/stage select/neutral maps)
        r = 0.46f; g = 0.55f; b = 0.68f;
        dens = (fogMode >= 2) ? 1.55f : 1.15f;
        nearL = (fogMode >= 2) ? 22.0f : 30.0f;
        farL = (fogMode >= 2) ? 215.0f : 275.0f;
        maxOp = (fogMode >= 2) ? 0.42f : 0.28f;

        if (!inBattle && fogMode < 2)
            return;

        switch (stageId)
        {
        // Rain & coastal storm stages (Okehazama, Hasedo Storm, Setouchi, Itsukushima, Anegawa)
        case 7: case 10: case 23: case 30: case 33: case 52: case 54: case 58:
            r = 0.40f; g = 0.49f; b = 0.61f;
            nearL = (fogMode >= 2) ? 18.0f : 26.0f;
            farL = (fogMode >= 2) ? 185.0f : 240.0f;
            maxOp = (fogMode >= 2) ? 0.46f : 0.32f;
            break;
        // Inferno & fire stages (Honno-ji, Ueda inferno, Daibutsuden Inferno, Osaka Summer)
        case 26: case 37: case 40: case 41: case 42: case 43: case 53: case 57:
            r = 0.58f; g = 0.27f; b = 0.16f;
            nearL = (fogMode >= 2) ? 20.0f : 28.0f;
            farL = (fogMode >= 2) ? 195.0f : 255.0f;
            maxOp = (fogMode >= 2) ? 0.44f : 0.30f;
            break;
        // Snow / northern cold mist (Northernmost, Kawanakajima, Hasedo, Tedorigawa, Osaka Winter)
        case 1: case 8: case 9: case 13: case 24: case 34: case 46: case 47: case 55: case 56:
            r = 0.62f; g = 0.69f; b = 0.80f;
            nearL = (fogMode >= 2) ? 19.0f : 27.0f;
            farL = (fogMode >= 2) ? 190.0f : 250.0f;
            maxOp = (fogMode >= 2) ? 0.45f : 0.30f;
            break;
        // Sunset / golden dusk battlefields (Yamazaki, Nagashino, Sekigahara, Azuchi, Ganryu)
        case 6: case 12: case 14: case 25: case 27: case 44: case 59: case 65:
            r = 0.66f; g = 0.48f; b = 0.33f;
            nearL = (fogMode >= 2) ? 22.0f : 30.0f;
            farL = (fogMode >= 2) ? 215.0f : 275.0f;
            maxOp = (fogMode >= 2) ? 0.40f : 0.26f;
            break;
        default:
            break;
        }
    }

    static bool anyHdrOrLevelAFxEnabled()
    {
        return basara::settings::hdrBloom() ||
               basara::settings::tonemap() > 0 ||
               basara::settings::depthFog() > 0 ||
               basara::settings::rimLight() > 0 ||
               basara::settings::waterContactFx() ||
               basara::remaster::v1SunShafts() > 0 ||
               basara::remaster::v1AnimeEdge() ||
               basara::remaster::v1CinemaGrade() ||
               basara::remaster::v1PhotoDof() ||
               basara::remaster::r1ColorblindMode() > 0 ||
               basara::remaster::r5LevelBLighting() ||
               basara::remaster::r5TemporalAA();
    }

    void applyHdrPostIfNeeded(RenderTarget &rt)
    {
        const bool wantBloom = basara::settings::hdrBloom();
        const int wantTonemap = basara::settings::tonemap();
        const int wantFog = basara::settings::depthFog();
        const int wantRim = basara::settings::rimLight();
        const bool wantWaterContact = basara::settings::waterContactFx();
        const int wantSun = basara::remaster::v1SunShafts();
        const bool wantAnimeEdge = basara::remaster::v1AnimeEdge();
        const bool wantGrade = basara::remaster::v1CinemaGrade();
        const bool wantDof = basara::remaster::v1PhotoDof();
        const int wantCb = basara::remaster::r1ColorblindMode();
        const bool wantLevelB = basara::remaster::r5LevelBLighting();
        const bool wantTaa = basara::remaster::r5TemporalAA();
        if ((!wantBloom && wantTonemap <= 0 && wantFog <= 0 && wantRim <= 0 && !wantWaterContact &&
             wantSun <= 0 && !wantAnimeEdge && !wantGrade && !wantDof && wantCb <= 0 &&
             !wantLevelB && !wantTaa) ||
            !rt.has3dDepth || rt.hdrBloomApplied || !rt.color || !rt.fbo)
            return;
        uint32_t activeW = rt.glW, activeH = rt.glH;
        activeRtGlBounds(rt, activeW, activeH);
        // Never apply full-screen post-processing to small auxiliary offscreen targets (e.g. 128x512, 256x512).
        if (activeW < 320u || activeH < 200u)
            return;
        rt.hdrBloomApplied = true;
        if (!ensureBloomResources(activeW, activeH))
            return;
        const Api &g = gl();
        setScissorTest(false);
        setPolygonOffsetFill(false);
        setDepthTest(false);
        setDepthMask(false);
        setBlendOff();
        setColorMask(true, true, true, true);
        bindVao(presentVao);

        // Snapshot active region of rt.color into hdrCopyTex to avoid read/write feedback hazard
        if (g.CopyImageSubData)
        {
            GsOpScope hdrCopyOp("applyHdrBloom:CopyImageSubData");
            g.CopyImageSubData(rt.color, kTexture2D, 0, 0, 0, 0,
                               hdrCopyTex, kTexture2D, 0, 0, 0, 0,
                               static_cast<GLsizei>(activeW), static_cast<GLsizei>(activeH), 1);
        }
        else if (g.BlitFramebuffer)
        {
            g.BindFramebuffer(kReadFramebuffer, rt.fbo);
            g.BindFramebuffer(kDrawFramebuffer, hdrCopyFbo);
            g.BlitFramebuffer(0, 0, static_cast<GLint>(activeW), static_cast<GLint>(activeH),
                              0, 0, static_cast<GLint>(activeW), static_cast<GLint>(activeH),
                              kColorBufferBit, kNearest);
            boundFbo = ~0u;
        }

        if (wantBloom)
        {
            // Bright pass -> bloom[0] (capped <= 960x540)
            bindFbo(bloomFbo[0]);
            setViewport(bloomW[0], bloomH[0]);
            useProgram(bloomBrightProg);
            bindTex2D(0u, hdrCopyTex);
            g.Uniform1i(locBrightSrc, 0);
            g.Uniform2f(locBrightInvDst, 1.0f / static_cast<float>(bloomW[0]), 1.0f / static_cast<float>(bloomH[0]));
            if (locBrightVfx >= 0)
                g.Uniform1i(locBrightVfx, basara::settings::vfxBloomBoost() ? 1 : 0);
            g.DrawArrays(kTriangles, 0, 3);

            // Dual-Kawase downsample 0 -> 1 -> 2
            useProgram(kawaseDownProg);
            for (int i = 1; i < 3; ++i)
            {
                bindFbo(bloomFbo[i]);
                setViewport(bloomW[i], bloomH[i]);
                bindTex2D(0u, bloomTex[i - 1]);
                g.Uniform1i(locKDownSrc, 0);
                g.Uniform2f(locKDownHalf, 0.5f / static_cast<float>(bloomW[i - 1]), 0.5f / static_cast<float>(bloomH[i - 1]));
                g.Uniform2f(locKDownInvDst, 1.0f / static_cast<float>(bloomW[i]), 1.0f / static_cast<float>(bloomH[i]));
                g.DrawArrays(kTriangles, 0, 3);
            }

            // Dual-Kawase upsample 2 -> 1 -> 0
            useProgram(kawaseUpProg);
            for (int i = 1; i >= 0; --i)
            {
                bindFbo(bloomFbo[i]);
                setViewport(bloomW[i], bloomH[i]);
                bindTex2D(0u, bloomTex[i + 1]);
                g.Uniform1i(locKUpSrc, 0);
                g.Uniform2f(locKUpHalf, 0.5f / static_cast<float>(bloomW[i + 1]), 0.5f / static_cast<float>(bloomH[i + 1]));
                g.Uniform2f(locKUpInvDst, 1.0f / static_cast<float>(bloomW[i]), 1.0f / static_cast<float>(bloomH[i]));
                g.Uniform1f(locKUpWeight, i == 0 ? 1.0f : 0.85f);
                g.DrawArrays(kTriangles, 0, 3);
            }
        }

        // Composite onto active region of rt.color (preserving alpha)
        bindFbo(rt.fbo);
        setViewport(rt.glW, rt.glH);
        setScissorTest(true);
        setScissorRect(0, 0, static_cast<GLsizei>(activeW), static_cast<GLsizei>(activeH));
        setColorMask(true, true, true, false);
        setBlendOff();
        useProgram(hdrCompProg);
        bindTex2D(0u, hdrCopyTex);
        bindTex2D(1u, wantBloom ? bloomTex[0] : hdrCopyTex);
        bindTex2D(2u, rt.depth ? rt.depth : hdrCopyTex);
        if (rt.depth)
            applyTexParamsById(rt.depth, kNearest, kNearest, kClampToEdge, kClampToEdge);
        g.Uniform1i(locHdrScene, 0);
        g.Uniform1i(locHdrBloom, 1);
        if (locHdrDepth >= 0)
            g.Uniform1i(locHdrDepth, 2);
        g.Uniform2f(locHdrInvRt, 1.0f / static_cast<float>(activeW), 1.0f / static_cast<float>(activeH));
        if (locHdrDepthInv >= 0)
            g.Uniform2f(locHdrDepthInv, 1.0f / static_cast<float>(rt.glW), 1.0f / static_cast<float>(rt.glH));
        if (locHdrDepthUv >= 0)
            g.Uniform2f(locHdrDepthUv,
                        static_cast<float>(activeW) / static_cast<float>(rt.glW),
                        static_cast<float>(activeH) / static_cast<float>(rt.glH));
        g.Uniform1i(locHdrUseBloom, wantBloom ? 1 : 0);
        g.Uniform1f(locHdrBloomStr, basara::settings::vfxBloomBoost() ? 0.52f : 0.42f);
        g.Uniform1i(locHdrTonemap, wantTonemap);
        if (locHdrFogCol >= 0 && locHdrFogRng >= 0)
        {
            float fr = 0.46f, fg = 0.55f, fb = 0.68f, fdens = 0.0f, fnear = 18.0f, ffar = 220.0f, fmax = 0.0f;
            if (wantFog > 0 && rt.depth != 0u)
                computeStageFogPreset(basara::settings::liveStageId(), basara::settings::liveInBattle(),
                                      wantFog, fr, fg, fb, fdens, fnear, ffar, fmax);
            g.Uniform4f(locHdrFogCol, fr, fg, fb, fdens);
            g.Uniform4f(locHdrFogRng, fnear, ffar, fmax, (wantFog > 0 && rt.depth != 0u) ? static_cast<float>(wantFog) : 0.0f);
        }
        if (locHdrR2Fx >= 0)
        {
            // Gate coarse depth-normal derivative passes off on 1x native targets (<960px wide)
            // to prevent blocky/flickering artifacts reported at scale 1.00.
            const bool depthNrmOk = (rt.depth != 0u && rt.glW >= 960u && rt.glH >= 400u);
            const float rimStr = (!depthNrmOk || wantRim <= 0) ? 0.0f : (wantRim >= 2 ? 0.34f : 0.19f);
            const float cwFlag = (depthNrmOk && wantWaterContact) ? 1.0f : 0.0f;
            const float zPacked = static_cast<float>(wantSun) + (wantGrade ? 4.0f : 0.0f) + static_cast<float>(wantCb * 8);
            const float wEdge = (rt.depth != 0u)
                ? (((depthNrmOk && wantAnimeEdge) ? 1.0f : 0.0f) + (wantDof ? 2.0f : 0.0f) +
                   ((depthNrmOk && wantLevelB) ? 4.0f : 0.0f) + (wantTaa ? 8.0f : 0.0f))
                : 0.0f;
            g.Uniform4f(locHdrR2Fx, rimStr, cwFlag, zPacked, wEdge);
        }
        g.DrawArrays(kTriangles, 0, 3);
        setScissorTest(false);

        setColorMask(true, true, true, true);
        bindVao(vao);
        g.BindBuffer(kArrayBuffer, vbo);
        useProgram(program);
        invalidateGlState();
        uCache.valid = false;
        fastUCache.valid = false;
    }

    void syncTexReplacements()
    {
        const bool dumpOn = basara::settings::dumpTextures();
        const bool replaceOn = basara::settings::loadReplacementTextures() ||
                               (basara::settings::modsEnabled() && !basara::mods::activeTextureDirs().empty());
        const uint64_t reloadSeq = basara::settings::textureReloadSeq() + basara::settings::modsReloadSeq();
        if (dumpOn == lastDumpSetting && replaceOn == lastReplaceSetting && reloadSeq == lastReplReloadSeq)
            return;

        if (dumpOn && !lastDumpSetting)
        {
            for (auto &kv : textures)
                kv.second.valid = false;
        }
        if (!replaceOn || reloadSeq != lastReplReloadSeq)
        {
            clearReplacementGlTextures();
        }
        lastDumpSetting = dumpOn;
        lastReplaceSetting = replaceOn;
        lastReplReloadSeq = reloadSeq;
        replacements.syncConfig(dumpOn, replaceOn, reloadSeq);
        replacements.publishStatus(static_cast<uint32_t>(replacementGlCache.size()), replTextureBytes);
    }

    GLuint resolveReplacementGlTex(const ps2x::tex_repl::TexReplKey &queryKey)
    {
        if (replacementMissCache.find(queryKey) != replacementMissCache.end())
            return 0u;

        auto git = replacementGlCache.find(queryKey);
        if (git == replacementGlCache.end() && queryKey.clutHash != 0u)
        {
            ps2x::tex_repl::TexReplKey noClut = queryKey;
            noClut.clutHash = 0u;
            git = replacementGlCache.find(noClut);
        }
        if (git != replacementGlCache.end() && git->second.id != 0u)
        {
            git->second.lastUse = ++useCounter;
            return git->second.id;
        }

        ps2x::tex_repl::TexReplKey matchedKey{};
        bool readyCpu = false;
        ps2x::tex_repl::ReadyReplacementCpu cpuTex;
        const bool allowUploadNow = (replUploadsThisFrame == 0u) ||
                                    (replUploadsThisFrame < kMaxReplUploadsPerFrame &&
                                     replUploadBytesThisFrame < kMaxReplUploadBytesPerFrame);
        if (!replacements.resolveReplacement(queryKey, matchedKey, readyCpu, cpuTex, allowUploadNow))
        {
            if (replacementMissCache.size() < 16384u)
                replacementMissCache.insert(queryKey);
            return 0u;
        }

        if (!readyCpu || cpuTex.width == 0u || cpuTex.height == 0u || cpuTex.rgba.empty())
            return 0u;

        const Api &g = gl();
        const uint64_t incoming = static_cast<uint64_t>(cpuTex.width) * cpuTex.height * 4u;
        while (replTextureBytes + incoming > kReplTextureBudget && !replacementGlCache.empty())
        {
            auto oldest = replacementGlCache.end();
            for (auto it = replacementGlCache.begin(); it != replacementGlCache.end(); ++it)
            {
                if (!(it->first == matchedKey) &&
                    (oldest == replacementGlCache.end() || it->second.lastUse < oldest->second.lastUse))
                {
                    oldest = it;
                }
            }
            if (oldest == replacementGlCache.end())
                break;
            replTextureBytes -= oldest->second.allocatedBytes;
            if (oldest->second.id)
            {
                forgetTexture(oldest->second.id);
                g.DeleteTextures(1, &oldest->second.id);
            }
            replacementGlCache.erase(oldest);
        }

        ReplacementGlTex &entry = replacementGlCache[matchedKey];
        const bool reuse = (entry.id != 0u && entry.allocatedBytes == incoming &&
                            entry.width == cpuTex.width && entry.height == cpuTex.height);
        if (entry.allocatedBytes)
        {
            replTextureBytes -= entry.allocatedBytes;
            entry.allocatedBytes = 0u;
        }
        if (!entry.id)
            g.GenTextures(1, &entry.id);
        if (!reuse)
            forgetTexture(entry.id);
        bindTex2D(0u, entry.id);
        g.PixelStorei(kUnpackAlignment, 4);
        if (reuse)
        {
            mippedReplacements.erase(entry.id);
            g.TexSubImage2D(kTexture2D, 0, 0, 0, cpuTex.width, cpuTex.height, kRgba, kUnsignedByte, cpuTex.rgba.data());
        }
        else
        {
            g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), cpuTex.width, cpuTex.height, 0, kRgba, kUnsignedByte, cpuTex.rgba.data());
        }
        entry.width = cpuTex.width;
        entry.height = cpuTex.height;
        entry.allocatedBytes = incoming;
        entry.lastUse = ++useCounter;
        replTextureBytes += incoming;
        ++replUploadsThisFrame;
        replUploadBytesThisFrame += incoming;
        replacements.noteReplacedFile(cpuTex.filename);
        return entry.id;
    }
    struct LastHostUpload
    {
        uint32_t dbp = 0, dbw = 0, dpsm = 0, dsax = 0, dsay = 0, rrw = 0, rrh = 0;
        uint32_t lo = 0, hi = 0;
        uint32_t sizeBytes = 0;
        uint64_t hash = 0;
    };
    std::unordered_map<uint32_t, LastHostUpload> lastHostUploads;
    struct SwizzledPageEntry
    {
        std::vector<uint8_t> bytes;
        uint64_t lastUse = 0;
    };
    std::unordered_map<uint64_t, SwizzledPageEntry> swizzledPageCache;
    void invalidateHostUploads(uint32_t lo, uint32_t hi)
    {
        for (auto it = lastHostUploads.begin(); it != lastHostUploads.end();)
        {
            if (it->second.lo < hi && lo < it->second.hi)
                it = lastHostUploads.erase(it);
            else
                ++it;
        }
    }
    struct PendingHostXfer
    {
        bool active = false;
        bool invalidated = false;
        GSTransferCommand cmd{};
        uint32_t lo = 0, hi = 0;
        uint32_t expectedBytes = 0;
    } pendingHostXfer;
    std::vector<RenderTarget> targets;
    uint64_t useCounter = 0, writeSeq = 0;
    // zzz-331: writeSeq at each of the last 16 presents (~0.27 s) to detect stale movie display targets.
    std::array<uint64_t, 16> presentSeqs{};
    unsigned presentSeqIndex = 0;
    uint64_t staleDisplaySubstitutions = 0;
    uint32_t staleDisplayFbp = 0, staleDisplaySource = 0;
    // O(1) VRAM block upload sequence (16,384 blocks = 4 MiB) + per-page write generation (512 pages = 4 MiB).
    // Replaces the old O(4096) linear uploadLog scan (and eliminates its 2048-entry history truncation bug).
    std::array<uint64_t, 16384> blockUploadSeq{};
    std::array<uint64_t, 512> pageWriteGen{};
    uint64_t vramWriteGen = 1u;
    uint64_t clutHash = 0;

    struct ClutFullCacheEntry
    {
        bool valid = false;
        uint32_t cbp = 0u;
        uint8_t cpsm = 0u;
        uint64_t gen = 0u;
        uint64_t hash = 0u;
        std::array<uint16_t, 512> clut{};
    };
    struct ClutPartialCacheEntry
    {
        bool valid = false;
        uint32_t cbp = 0u;
        uint8_t cpsm = 0u;
        uint8_t csa = 0u;
        bool fourBit = false;
        uint64_t gen = 0u;
        uint32_t first = 0u;
        uint32_t count = 0u;
        std::array<uint32_t, 256> words{};
    };
    std::array<ClutFullCacheEntry, 512> clutFullCache{};
    std::array<ClutPartialCacheEntry, 512> clutPartialCache{};
    bool lastFullClutValid = false;
    uint32_t lastFullClutCbp = 0u;
    uint8_t lastFullClutCpsm = 0u;
    uint64_t lastFullClutGen = 0u;
    bool lastPartialClutValid = false;
    uint32_t lastPartialClutCbp = 0u;
    uint8_t lastPartialClutCpsm = 0u;
    uint8_t lastPartialClutCsm = 0u;
    uint8_t lastPartialClutCsa = 0u;
    bool lastPartialClutFourBit = false;
    GSTexClutReg lastPartialClutTexclut{};
    uint64_t lastPartialClutGen = 0u;

    void markBlocksUploaded(uint32_t lo, uint32_t hi, bool bytesChanged)
    {
        const uint64_t seq = ++writeSeq;
        if (hi <= lo)
            return;
        const auto markRange = [&](uint32_t a, uint32_t b, uint64_t gen)
        {
            if (a >= 16384u)
                return;
            if (b > 16384u)
                b = 16384u;
            for (uint32_t blk = a; blk < b; ++blk)
                blockUploadSeq[blk] = seq;
            if (bytesChanged && a < b)
            {
                const uint32_t pLo = a >> 5u;
                const uint32_t pHi = std::min<uint32_t>((b + 31u) >> 5u, 512u);
                for (uint32_t p = pLo; p < pHi; ++p)
                    pageWriteGen[p] = gen;
            }
        };
        const uint64_t gen = bytesChanged ? ++vramWriteGen : vramWriteGen;
        markRange(lo, hi, gen);
        if (hi > 16384u)
            markRange(0u, hi - 16384u, gen);
    }

    void resetClutCaches()
    {
        for (auto &e : clutFullCache)
            e.valid = false;
        for (auto &e : clutPartialCache)
            e.valid = false;
        lastFullClutValid = false;
        lastPartialClutValid = false;
    }

    struct Stats
    {
        uint64_t shuffles = 0;
        uint64_t draws = 0, batches = 0, skippedPsm = 0, unsupportedBlend = 0, texDecodes = 0, texHits = 0, texReuse = 0, xferSkips = 0, xferMemcpy = 0, skippedPrim = 0;
        uint64_t ringWraps = 0, ringStalls = 0, oversizedBatches = 0, barriers = 0, softBlendBatches = 0;
        uint64_t zbpChanges = 0, zbpFallback = 0, depthTextures = 0;
        uint64_t wrapBatches = 0, wrapTris = 0, wrapDraws = 0;
        uint64_t pointDraws = 0, fbaDraws = 0, pabeDraws = 0;
        uint64_t shaderErrors = 0;
        uint64_t prevShuffles = 0, prevDraws = 0, prevBatches = 0, prevSkippedPsm = 0, prevUnsupportedBlend = 0;
        uint64_t prevTexDecodes = 0, prevTexHits = 0, prevTexReuse = 0, prevXferSkips = 0, prevXferMemcpy = 0, prevSkippedPrim = 0;
        uint64_t prevRingWraps = 0, prevRingStalls = 0, prevOversizedBatches = 0, prevBarriers = 0, prevSoftBlendBatches = 0;
        uint64_t prevZbpChanges = 0, prevZbpFallback = 0, prevDepthTextures = 0;
        uint64_t prevWrapBatches = 0, prevWrapTris = 0, prevWrapDraws = 0;
        uint64_t prevPointDraws = 0, prevFbaDraws = 0, prevPabeDraws = 0;
        bool alertedSkippedPrim = false;
        bool alertedSkippedPsm = false;
        bool alertedUnsupportedBlend = false;
        bool alertedRingStall = false;
        bool alertedOversized = false;
        std::string lastSkipReason;
        std::string lastShaderError;
        std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    } stats;
    bool statsEnabled = std::getenv("GOW_GS_HW_STATS") != nullptr;
    bool wrapGroupOn = [] { const char *v = std::getenv("GOW_GS_WRAP_GROUP"); return !(v && v[0] == '0'); }();

    const Api &gl() const { return context.gl(); }

    GLuint compile(GLenum type, const char *src)
    {
        const Api &g = gl();
        const GLuint sh = g.CreateShader(type);
        g.ShaderSource(sh, 1, &src, nullptr);
        g.CompileShader(sh);
        GLint ok = 0;
        g.GetShaderiv(sh, kCompileStatus, &ok);
        if (!ok)
        {
            char log[2048];
            GLsizei n = 0;
            g.GetShaderInfoLog(sh, sizeof(log), &n, log);
            std::fprintf(stderr, "[gs-hw] shader error: %s\n", log);
            ++stats.shaderErrors;
            stats.lastShaderError = log;
            ps2x::bug_catcher::reportGsAnomaly(ps2x::bug_catcher::TriggerKind::GsShaderError,
                                              stats.shaderErrors,
                                              std::string("compile error: ") + log);
            g.DeleteShader(sh);
            return 0;
        }
        return sh;
    }

    bool loadOrCompileProgram(const char *label,
                              std::initializer_list<const char *> vsParts,
                              std::initializer_list<const char *> fsParts,
                              GLuint &outProgram,
                              bool *outCached = nullptr)
    {
        const Api &g = gl();
        std::string err;
        if (shaderCache.getOrCreateProgram(
                g, label, vsParts, fsParts,
                [this](GLenum type, const char *src) { return compile(type, src); },
                outProgram, err, outCached))
        {
            return true;
        }
        if (!err.empty() && err != "shader compile failed")
        {
            std::fprintf(stderr, "[gs-hw] link error (%s): %s\n", label, err.c_str());
            ++stats.shaderErrors;
            stats.lastShaderError = err;
            ps2x::bug_catcher::reportGsAnomaly(ps2x::bug_catcher::TriggerKind::GsShaderError,
                                              stats.shaderErrors,
                                              std::string("link error (") + label + "): " + err);
        }
        return false;
    }

    bool ensure()
    {
        if (initialized)
            return true;
        if (failed)
            return false;
        std::string error;
        if (!context.Create(error) || !gl().hwRaster)
        {
            std::fprintf(stderr, "[gs-hw] GL unavailable: %s\n", error.c_str());
            failed = true;
            return false;
        }
        const Api &g = gl();
        shaderCache.initialize(g, "cache/gl_shaders");
        if (!loadOrCompileProgram("main", {kVsSource}, {kFsSource, kReinterpretSource, kFsTail}, program))
        {
            failed = true;
            return false;
        }
        const auto loc = [&](const char *name) { return g.GetUniformLocation(program, name); };
        locInvSize = loc("uInvSize"); locTex = loc("uTex"); locTexSize = loc("uTexSize"); locTexDim = loc("uTexDim"); locTme = loc("uTme");
        locFst = loc("uFst"); locTfx = loc("uTfx"); locTcc = loc("uTcc"); locIip = loc("uIip"); locAte = loc("uAte");
        locAtst = loc("uAtst"); locFailTint = loc("uFailTint"); locAref = loc("uAref"); locPass = loc("uPass"); locBlendScale = loc("uBlendScale");
        locReinterp = loc("uReinterp"); locDate = loc("uDate"); locDatm = loc("uDatm"); locDest = loc("uDest"); locZTex = loc("uZTex"); locZMax = loc("uZMax"); locTables = loc("uTables"); locRtColor = loc("uRtColor"); locPalette = loc("uPalette");
        locTexFmt = loc("uTexFmt"); locTexFmt2 = loc("uTexFmt2"); locRtFmt = loc("uRtFmt"); locRtFmt2 = loc("uRtFmt2");
        locTex0 = loc("uTex0"); locRtPx = loc("uRtPx");
        locIndexed = loc("uIndexed"); locLinear = loc("uLinear"); locAniso = loc("uAniso"); locSpriteUpscale = loc("uSpriteUpscale"); locWrap = loc("uWrap"); locIdxPalette = loc("uIdxPalette");
        locSwBlend = loc("uSwBlend"); locColClamp = loc("uColClamp"); locPabe = loc("uPabe"); locFba = loc("uFba"); locAbcd = loc("uAbcd"); locFix = loc("uFix");
        locZAlias = loc("uZAlias"); locZAliasWrite = loc("uZAliasWrite"); locZAliasMax = loc("uZAliasMax");
        locRtTex24 = loc("uRtTex24"); locTa0 = loc("uTa0"); locTa1 = loc("uTa1"); locAem = loc("uAem");
        locRtHalfOffset = loc("uRtHalfOffset");

        if (loadOrCompileProgram("main_fast", {kVsSource}, {kFsFastSource}, fastProgram))
        {
            const auto floc = [&](const char *name) { return g.GetUniformLocation(fastProgram, name); };
            fastLocs.invSize = floc("uInvSize"); fastLocs.tex = floc("uTex"); fastLocs.texSize = floc("uTexSize");
            fastLocs.texDim = floc("uTexDim"); fastLocs.tme = floc("uTme"); fastLocs.fst = floc("uFst");
            fastLocs.tfx = floc("uTfx"); fastLocs.tcc = floc("uTcc"); fastLocs.iip = floc("uIip");
            fastLocs.linear = floc("uLinear"); fastLocs.rtTex24 = floc("uRtTex24"); fastLocs.ta0 = floc("uTa0");
            fastLocs.ta1 = floc("uTa1"); fastLocs.aem = floc("uAem"); fastLocs.ate = floc("uAte");
            fastLocs.atst = floc("uAtst"); fastLocs.aref = floc("uAref"); fastLocs.pass = floc("uPass");
            fastLocs.blendScale = floc("uBlendScale"); fastLocs.rtHalfOffset = floc("uRtHalfOffset"); fastLocs.fba = floc("uFba");
        }

        g.GenVertexArrays(1, &vao);
        g.BindVertexArray(vao);
        g.GenBuffers(1, &vbo);
        g.GenBuffers(1, &spillVbo);
        g.BindBuffer(kArrayBuffer, vbo);
        const GLsizei stride = sizeof(HwVertex);
        static const bool ringOff = []
        {
            const char *v = std::getenv("GOW_GS_HW_RING");
            return v && v[0] == '0';
        }();
        vertexRing = !ringOff && g.BindVertexBuffer && g.VertexAttribFormat && g.VertexAttribBinding;
        if (vertexRing)
        {
            bool immutable = false;
            if (g.BufferStorage && g.MapBufferRange)
            {
                constexpr GLbitfield kDynamicStorageBit = 0x0100;
                g.BufferStorage(kArrayBuffer, kVertexRingBytes, nullptr, kDynamicStorageBit | kMapWriteBit | kMapPersistentBit | kMapCoherentBit);
                vertexRingMap = static_cast<uint8_t *>(g.MapBufferRange(kArrayBuffer, 0, kVertexRingBytes, kMapWriteBit | kMapPersistentBit | kMapCoherentBit));
                immutable = true;
            }
            if (!vertexRingMap)
            {
                if (immutable)
                {
                    g.DeleteBuffers(1, &vbo);
                    g.GenBuffers(1, &vbo);
                    g.BindBuffer(kArrayBuffer, vbo);
                }
                g.BufferData(kArrayBuffer, kVertexRingBytes, nullptr, kStreamDraw);
            }
            const GLint sizes[6] = {2, 1, 4, 3, 2, 4};
            const GLuint offsets[6] = {offsetof(HwVertex, x), offsetof(HwVertex, z), offsetof(HwVertex, r),
                                       offsetof(HwVertex, s), offsetof(HwVertex, u), offsetof(HwVertex, cu0)};
            for (GLuint i = 0; i < 6; ++i)
            {
                g.VertexAttribFormat(i, sizes[i], kFloat, kFalse, offsets[i]);
                g.VertexAttribBinding(i, 0);
                g.EnableVertexAttribArray(i);
            }
            g.BindVertexBuffer(0, vbo, 0, stride);
        }
        else
        {
            g.VertexAttribPointer(0, 2, kFloat, kFalse, stride, reinterpret_cast<const void *>(offsetof(HwVertex, x)));
            g.VertexAttribPointer(1, 1, kFloat, kFalse, stride, reinterpret_cast<const void *>(offsetof(HwVertex, z)));
            g.VertexAttribPointer(2, 4, kFloat, kFalse, stride, reinterpret_cast<const void *>(offsetof(HwVertex, r)));
            g.VertexAttribPointer(3, 3, kFloat, kFalse, stride, reinterpret_cast<const void *>(offsetof(HwVertex, s)));
            g.VertexAttribPointer(4, 2, kFloat, kFalse, stride, reinterpret_cast<const void *>(offsetof(HwVertex, u)));
            g.VertexAttribPointer(5, 4, kFloat, kFalse, stride, reinterpret_cast<const void *>(offsetof(HwVertex, cu0)));
            for (GLuint i = 0; i < 6; ++i)
                g.EnableVertexAttribArray(i);
        }
        buildTables();
        if (loadOrCompileProgram("shuffle", {kShuffleVs}, {kShuffleFs}, shuffleProgram))
        {
            const auto sloc = [&](const char *name) { return g.GetUniformLocation(shuffleProgram, name); };
            locShInvSize = sloc("uInvSize"); locShSrc = sloc("uSrc"); locShSrcZ = sloc("uSrcZ"); locShZMax = sloc("uZMax");
            locShHs = sloc("uHs"); locShHd = sloc("uHd"); locShScale = sloc("uScale"); locShSrcScale = sloc("uSrcScale"); locShTexa = sloc("uTexa");
            g.GenVertexArrays(1, &shuffleVao);
            g.BindVertexArray(shuffleVao);
            g.GenBuffers(1, &shuffleVbo);
            g.BindBuffer(kArrayBuffer, shuffleVbo);
            shuffleRing = vertexRing && g.BufferStorage && g.MapBufferRange;
            if (shuffleRing)
            {
                constexpr GLbitfield kDynamicStorageBit = 0x0100;
                g.BufferStorage(kArrayBuffer, kShuffleRingBytes, nullptr, kDynamicStorageBit | kMapWriteBit | kMapPersistentBit | kMapCoherentBit);
                shuffleRingMap = static_cast<uint8_t *>(g.MapBufferRange(kArrayBuffer, 0, kShuffleRingBytes, kMapWriteBit | kMapPersistentBit | kMapCoherentBit));
                if (!shuffleRingMap)
                {
                    g.DeleteBuffers(1, &shuffleVbo);
                    g.GenBuffers(1, &shuffleVbo);
                    g.BindBuffer(kArrayBuffer, shuffleVbo);
                    shuffleRing = false;
                }
            }
            if (shuffleRing)
            {
                g.VertexAttribFormat(0, 2, kFloat, kFalse, offsetof(ShuffleVertex, x));
                g.VertexAttribFormat(1, 2, kFloat, kFalse, offsetof(ShuffleVertex, ox));
                g.VertexAttribBinding(0, 0);
                g.VertexAttribBinding(1, 0);
                g.EnableVertexAttribArray(0);
                g.EnableVertexAttribArray(1);
                g.BindVertexBuffer(0, shuffleVbo, 0, sizeof(ShuffleVertex));
            }
            else
            {
                g.VertexAttribPointer(0, 2, kFloat, kFalse, sizeof(ShuffleVertex), reinterpret_cast<const void *>(offsetof(ShuffleVertex, x)));
                g.VertexAttribPointer(1, 2, kFloat, kFalse, sizeof(ShuffleVertex), reinterpret_cast<const void *>(offsetof(ShuffleVertex, ox)));
                g.EnableVertexAttribArray(0);
                g.EnableVertexAttribArray(1);
            }
            g.BindVertexArray(vao);
            g.BindBuffer(kArrayBuffer, vbo);
        }
        if (loadOrCompileProgram("present", {kPresentVs}, {kPresentFs}, presentProgram))
        {
#ifdef BASARA_REPLAY_HAS_FFMPEG
            basara::replay::registerMp4Encoder([](const std::string &outPath,
                                                  const std::vector<std::vector<uint8_t>> &frames,
                                                  int width, int height, int fps,
                                                  std::string &errOut) -> bool {
                AVFormatContext *fmt = nullptr;
                if (avformat_alloc_output_context2(&fmt, nullptr, "mp4", outPath.c_str()) < 0 || !fmt)
                { errOut = "alloc_ctx"; return false; }
                const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
                if (!codec)
                { avformat_free_context(fmt); errOut = "no_mpeg4_codec"; return false; }
                AVStream *st = avformat_new_stream(fmt, nullptr);
                if (!st)
                { avformat_free_context(fmt); errOut = "new_stream"; return false; }
                AVCodecContext *c = avcodec_alloc_context3(codec);
                if (!c)
                { avformat_free_context(fmt); errOut = "alloc_codec"; return false; }
                c->codec_id = AV_CODEC_ID_MPEG4;
                c->bit_rate = 1800000;
                c->width = width;
                c->height = height;
                c->time_base = {1, fps};
                st->time_base = c->time_base;
                c->framerate = {fps, 1};
                c->gop_size = 12;
                c->max_b_frames = 1;
                c->pix_fmt = AV_PIX_FMT_YUV420P;
                if (fmt->oformat->flags & AVFMT_GLOBALHEADER)
                    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
                if (avcodec_open2(c, codec, nullptr) < 0)
                { avcodec_free_context(&c); avformat_free_context(fmt); errOut = "open_codec"; return false; }
                avcodec_parameters_from_context(st->codecpar, c);
                if (!(fmt->oformat->flags & AVFMT_NOFILE))
                {
                    if (avio_open(&fmt->pb, outPath.c_str(), AVIO_FLAG_WRITE) < 0)
                    { avcodec_free_context(&c); avformat_free_context(fmt); errOut = "avio_open"; return false; }
                }
                if (avformat_write_header(fmt, nullptr) < 0)
                {
                    if (!(fmt->oformat->flags & AVFMT_NOFILE)) avio_closep(&fmt->pb);
                    avcodec_free_context(&c); avformat_free_context(fmt); errOut = "write_header"; return false;
                }
                SwsContext *sws = sws_getContext(width, height, AV_PIX_FMT_RGB24,
                                                 width, height, AV_PIX_FMT_YUV420P,
                                                 SWS_BILINEAR, nullptr, nullptr, nullptr);
                AVFrame *fr = av_frame_alloc();
                fr->format = c->pix_fmt; fr->width = width; fr->height = height;
                av_frame_get_buffer(fr, 0);
                AVPacket *pkt = av_packet_alloc();
                auto drain = [&]() {
                    while (avcodec_receive_packet(c, pkt) == 0)
                    {
                        av_packet_rescale_ts(pkt, c->time_base, st->time_base);
                        pkt->stream_index = st->index;
                        av_interleaved_write_frame(fmt, pkt);
                        av_packet_unref(pkt);
                    }
                };
                for (size_t i = 0; i < frames.size(); ++i)
                {
                    av_frame_make_writable(fr);
                    const uint8_t *srcSlice[1] = {frames[i].data()};
                    int srcStride[1] = {width * 3};
                    sws_scale(sws, srcSlice, srcStride, 0, height, fr->data, fr->linesize);
                    fr->pts = static_cast<int64_t>(i);
                    if (avcodec_send_frame(c, fr) == 0)
                        drain();
                }
                avcodec_send_frame(c, nullptr);
                drain();
                av_write_trailer(fmt);
                av_packet_free(&pkt);
                av_frame_free(&fr);
                sws_freeContext(sws);
                if (!(fmt->oformat->flags & AVFMT_NOFILE)) avio_closep(&fmt->pb);
                avcodec_free_context(&c);
                avformat_free_context(fmt);
                return true;
            });
#endif
            locPresentSrc = g.GetUniformLocation(presentProgram, "uSrc");
            locPresentOffset = g.GetUniformLocation(presentProgram, "uSrcOffset");
            locPresentEdge = g.GetUniformLocation(presentProgram, "uSrcEdge");
            locPresentScale = g.GetUniformLocation(presentProgram, "uSrcScale");
            locPresentCas = g.GetUniformLocation(presentProgram, "uCasSharpness");
            locPresentFxaa = g.GetUniformLocation(presentProgram, "uFxaa");
            locPresentShadeBoost = g.GetUniformLocation(presentProgram, "uShadeBoost");
            locPresentShadeParams = g.GetUniformLocation(presentProgram, "uShadeParams");
            locPresentPostPreset = g.GetUniformLocation(presentProgram, "uPostPreset");
            locPresentFilter = g.GetUniformLocation(presentProgram, "uPresentFilter");
            locPresentSubpixY = g.GetUniformLocation(presentProgram, "uSrcSubpixY");
            g.GenVertexArrays(1, &presentVao);
            g.BindVertexArray(vao);
        }
        // gow-native-pc (patch 94): warm CLUT-from-target shader at init to avoid first-use frame hitch.
        static const bool warmShaders = !(std::getenv("GOW_GS_WARM_SHADERS") && std::getenv("GOW_GS_WARM_SHADERS")[0] == '0');
        if (warmShaders)
        {
            const auto began = std::chrono::steady_clock::now();
            if (ensureClutProgram())
            {
                g.BindFramebuffer(kFramebuffer, 0);
                std::fprintf(stderr, "[gs-warm] clut program ready during init (%.1f ms)\n",
                             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
            }
        }
        {
            const auto &cs = shaderCache.stats();
            std::fprintf(stderr, "[gs-shader-cache] init summary hits=%u misses=%u invalidated=%u totalMs=%.2f supported=%d enabled=%d\n",
                         cs.hits, cs.misses, cs.invalidated, cs.totalMs, cs.supported ? 1 : 0, cs.enabled ? 1 : 0);
        }
        invalidateGlState();
        maxTexSize = 8192u;
        {
            GLint queriedMaxTex = 8192;
            g.GetIntegerv(kMaxTextureSize, &queriedMaxTex);
            if (queriedMaxTex >= 2048)
                maxTexSize = static_cast<uint32_t>(queriedMaxTex);
        }
        maxHwAniso = 1.0f;
        if (g.GetFloatv && g.TexParameterf)
        {
            while (g.GetError() != kNoError)
            {
            }
            float queriedAniso = 1.0f;
            g.GetFloatv(kMaxTextureMaxAnisotropyExt, &queriedAniso);
            if (g.GetError() == kNoError && queriedAniso >= 1.0f)
                maxHwAniso = std::clamp(queriedAniso, 1.0f, 16.0f);
        }
        scale = basara::settings::upscale();
        std::fprintf(stderr, "[gs-hw] render-target renderer ready, scale %.2f maxAniso=%.0f (%s)\n", scale, maxHwAniso,
                     reinterpret_cast<const char *>(g.GetString(kRenderer)));
        initialized = true;
        basara::text_bridge::setGsBackendReady(true);
        syncTexReplacements();
        return true;
    }

    // forward page tables of every texture format + inverse tables (in-page pixel index -> in-page x/y) of the render-target
    // formats, in one R16UI texture (2048 entries per row)
    void buildTables()
    {
        const Api &g = gl();
        std::vector<uint16_t> data;
        const uint32_t psms[] = {0x00, 0x01, 0x02, 0x0A, 0x13, 0x14, 0x1B, 0x24, 0x2C};
        for (const uint32_t psm : psms)
        {
            const GSSwizzle::Format &f = GSSwizzle::GetFormat(psm);
            if (!f.table || tableOffset.count(f.table))
                continue;
            const uint32_t size = 32u << (f.pageShiftX + f.pageShiftY);
            tableOffset[f.table] = static_cast<uint32_t>(data.size());
            data.insert(data.end(), f.table, f.table + size);
        }
        for (const uint32_t psm : {0x00u, 0x01u, 0x02u, 0x0Au})
        {
            const GSSwizzle::Format &f = GSSwizzle::GetFormat(psm);
            const uint32_t pageSize = 1u << (f.pageShiftX + f.pageShiftY);
            inverseOffset[psm] = static_cast<uint32_t>(data.size());
            data.resize(data.size() + pageSize, 0);
            uint16_t *inv = &data[inverseOffset[psm]];
            for (uint32_t e = 0; e < pageSize; ++e)
                inv[f.table[e]] = static_cast<uint16_t>(e);
        }
        const uint32_t rows = static_cast<uint32_t>((data.size() + 2047u) / 2048u);
        data.resize(static_cast<size_t>(rows) * 2048u, 0);
        g.GenTextures(1, &tableTex);
        g.BindTexture(kTexture2D, tableTex);
        g.PixelStorei(kUnpackAlignment, 1);
        g.TexImage2D(kTexture2D, 0, 0x8234 /*R16UI*/, 2048, rows, 0, 0x8D94 /*RED_INTEGER*/, 0x1403 /*UNSIGNED_SHORT*/, data.data());
        g.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
        g.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
        g.GenTextures(1, &paletteTex);
        g.BindTexture(kTexture2D, paletteTex);
        g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), 256, 1, 0, kRgba, kUnsignedByte, nullptr);
        g.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
        g.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
    }

    // ---- render targets -------------------------------------------------------------------------------------------
    RenderTarget &target(uint32_t fbp, uint32_t fbw)
    {
        for (RenderTarget &t : targets)
            if (t.fbp == fbp && t.fbw >= fbw)
                return t;
        static const bool rtLog = std::getenv("GOW_GS_HW_RTLOG") != nullptr;
        if (rtLog)
            std::fprintf(stderr, "[gs-hw-rt] new/grow fbp=%u fbw=%u\n", fbp, fbw);
        for (RenderTarget &t : targets) // grow an existing one
            if (t.fbp == fbp)
            {
                destroy(t);
                createTarget(t, fbp, fbw);
                return t;
            }
        targets.emplace_back();
        createTarget(targets.back(), fbp, fbw);
        return targets.back();
    }

    void destroy(RenderTarget &t)
    {
        const Api &g = gl();
        if (t.fbo)
        {
            if (boundFbo == t.fbo)
                boundFbo = ~0u;
            g.DeleteFramebuffers(1, &t.fbo);
        }
        if (t.color)
        {
            forgetTexture(t.color);
            g.DeleteTextures(1, &t.color);
        }
        for (const auto &kv : t.depthByZbp)
            if (kv.second)
            {
                forgetTexture(kv.second);
                g.DeleteTextures(1, &kv.second);
            }
        bool owned = false;
        for (const auto &kv : t.depthByZbp)
            if (kv.second == t.depth)
                owned = true;
        if (t.depth && !owned)
        {
            forgetTexture(t.depth);
            g.DeleteTextures(1, &t.depth);
        }
        t = {};
    }

    float targetScaleFor(uint32_t fbw) const
    {
        // Keep narrow offscreen blur/glow/shuffle work targets (<= 256 px wide) at 1x native
        // so fixed-texel blur offsets, radial feedback, and reinterpretation stay exact.
        static const bool fullScaleSmallRt = (std::getenv("BASARA_UPSCALE_SMALL_RT") != nullptr &&
                                              std::getenv("BASARA_UPSCALE_SMALL_RT")[0] != '0');
        if (!fullScaleSmallRt && fbw <= 4u && scale > 1.01f)
            return 1.0f;
        const float maxDim = static_cast<float>(std::max<uint32_t>(std::max<uint32_t>(fbw, 1u) * 64u, 512u));
        const float maxSafe = static_cast<float>(maxTexSize) / maxDim;
        return std::min(scale, std::max(1.0f, maxSafe));
    }

    void createTarget(RenderTarget &t, uint32_t fbp, uint32_t fbw)
    {
        const Api &g = gl();
        t.fbp = fbp;
        t.psm = 0;
        t.fbw = std::max<uint32_t>(fbw, 1u);
        t.activeFbw = t.fbw;
        t.pxW = t.fbw * 64u;
        t.pxH = 512u;
        t.targetScale = targetScaleFor(t.fbw);
        t.glW = static_cast<uint32_t>(std::ceil(t.pxW * t.targetScale));
        t.glH = static_cast<uint32_t>(std::ceil(t.pxH * t.targetScale));
        g.GenTextures(1, &t.color);
        forgetTexture(t.color);
        bindTex2D(0u, t.color);
        g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), t.glW, t.glH, 0, kRgba, kUnsignedByte, nullptr);
        applyTexParamsById(t.color, kLinear, kLinear, kRepeat, kRepeat);
        g.GenFramebuffers(1, &t.fbo);
        g.BindFramebuffer(kFramebuffer, t.fbo);
        boundFbo = t.fbo;
        g.FramebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, t.color, 0);
        g.ClearColor(0.f, 0.f, 0.f, 0.f);
        g.Clear(kColorBufferBit);
        std::fprintf(stderr, "[gs-hw] render target fbp=%u fbw=%u -> %ux%u (%.2fx)\n", fbp, t.fbw, t.glW, t.glH, t.targetScale);
    }

    static constexpr size_t kDepthsPerTarget = 4;

    void attachDepth(RenderTarget &t, uint32_t zbp)
    {
        const Api &g = gl();
        static const bool perZbp = !(std::getenv("GOW_GS_DEPTH_PER_ZBP") && std::getenv("GOW_GS_DEPTH_PER_ZBP")[0] == '0');
        const auto makeDepth = [&]()
        {
            GLuint depth = 0;
            g.GenTextures(1, &depth);
            forgetTexture(depth);
            bindTex2D(0u, depth);
            g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kDepthComponent32F), t.glW, t.glH, 0, kDepthComponent, kFloat, nullptr);
            g.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
            g.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
            bindFbo(t.fbo);
            g.FramebufferTexture2D(kFramebuffer, kDepthAttachment, kTexture2D, depth, 0);
            setScissorTest(false);
            g.ClearDepth(0.0);
            g.Clear(kDepthBufferBit);
            t.depthByZbp[zbp] = depth;
            t.depth = depth;
            t.zbp = zbp;
            ++stats.depthTextures;
            std::fprintf(stderr, "[gs-hw] depth fbp=%u zbp=%x -> %ux%u (%zu for this target)\n", t.fbp, zbp, t.glW, t.glH,
                         t.depthByZbp.size());
        };
        if (!perZbp)
        {
            if (!t.depth)
                makeDepth();
            else if (t.zbp != zbp)
                ++stats.zbpChanges;
            t.zbp = zbp;
            return;
        }
        const auto it = t.depthByZbp.find(zbp);
        if (it != t.depthByZbp.end())
        {
            if (t.depth != it->second)
            {
                bindFbo(t.fbo);
                g.FramebufferTexture2D(kFramebuffer, kDepthAttachment, kTexture2D, it->second, 0);
                t.depth = it->second;
                ++stats.zbpChanges;
            }
            t.zbp = zbp;
            return;
        }
        if (t.depth && t.depthByZbp.size() >= kDepthsPerTarget)
        {
            ++stats.zbpFallback;
            t.zbp = zbp;
            return;
        }
        makeDepth();
    }

    // ---- textures -------------------------------------------------------------------------------------------------
    static bool isIndexed(uint8_t psm)
    {
        return psm == GS_PSM_T8 || psm == GS_PSM_T8H || psm == GS_PSM_T4 || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH;
    }

    Texture &textureFor(const GSDrawState &s)
    {
        const GSTex0Reg &t = s.context.tex0;
        uint64_t key = t.tbp0 | (static_cast<uint64_t>(t.tbw) << 14) | (static_cast<uint64_t>(t.psm & 63) << 20) |
                       (static_cast<uint64_t>(s.textureWidth) << 26) | (static_cast<uint64_t>(s.textureHeight) << 38);
        key = key * 1099511628211ull ^ (static_cast<uint64_t>(s.texa.ta0) | (static_cast<uint64_t>(s.texa.ta1) << 8) | (static_cast<uint64_t>(s.texa.aem) << 16));
        if (isIndexed(t.psm))
        {
            key = key * 1099511628211ull ^ clutHash;
            key = key * 1099511628211ull ^ (t.cpsm | (t.csm << 8) | (t.csa << 16));
        }
        Texture &tex = textures[key];
        tex.lastUse = ++useCounter;
        if (tex.valid)
        {
            ++stats.texHits;
            return tex;
        }
        if (textureSourceUnchanged(tex))
        {
            ++stats.texHits;
            return tex;
        }
        ++stats.texDecodes;
        classifyTexture(s);
        const Api &g = gl();
        std::vector<uint32_t> pixels;
        decodeDirect(s, pixels);
        static const int texDumpLimit = std::getenv("GOW_GS_HW_TEXDUMP") ? std::atoi(std::getenv("GOW_GS_HW_TEXDUMP")) : 0;
        static int texDumped = 0;
        if (texDumped < texDumpLimit && s.textureWidth > 16)
        {
            char name[96];
            std::snprintf(name, sizeof(name), "gs_hw_tex_%02d_tbp%x_psm%u_%ux%u.ppm", texDumped++, t.tbp0, t.psm, s.textureWidth, s.textureHeight);
            if (FILE *f = std::fopen(name, "wb"))
            {
                std::fprintf(f, "P6 %u %u 255 ", s.textureWidth, s.textureHeight);
                for (uint32_t px : pixels)
                {
                    const uint8_t rgb[3] = {static_cast<uint8_t>(px), static_cast<uint8_t>(px >> 8), static_cast<uint8_t>(px >> 16)};
                    std::fwrite(rgb, 1, 3, f);
                }
                std::fclose(f);
            }
        }
        tex.width = std::max<uint32_t>(1u, s.textureWidth);
        tex.height = std::max<uint32_t>(1u, s.textureHeight);
        tex.pixelHash = fastHash64(reinterpret_cast<const uint8_t *>(pixels.data()), pixels.size() * sizeof(uint32_t));
        tex.pixelHashed = true;
        if (basara::settings::dumpTextures())
        {
            const uint32_t metaBits =
                static_cast<uint32_t>(t.psm & 0x3Fu) |
                (static_cast<uint32_t>(t.tw & 0xFu) << 6u) |
                (static_cast<uint32_t>(t.th & 0xFu) << 10u) |
                (static_cast<uint32_t>(s.texa.ta0 & 0xFFu) << 15u) |
                ((s.texa.aem ? 1u : 0u) << 23u) |
                (static_cast<uint32_t>(s.texa.ta1 & 0xFFu) << 24u);
            replacements.queueDumpDirect(tex.pixelHash, metaBits, tex.width, tex.height, pixels);
        }
        tex.blockLo = t.tbp0;
        tex.blockHi = t.tbp0 + spanBlocks(t.psm, t.tbw, tex.height, t.tbp0);
        if (vram && tex.blockHi > tex.blockLo)
        {
            const uint64_t lo = static_cast<uint64_t>(tex.blockLo) * 256u;
            const uint64_t hi = std::min<uint64_t>(static_cast<uint64_t>(tex.blockHi) * 256u, vramSize);
            if (lo < hi)
            {
                tex.srcHash = fastHash64(vram + lo, static_cast<size_t>(hi - lo));
                tex.srcHashed = true;
            }
        }
        if (tex.sharedId)
        {
            tex.id = 0;
            tex.sharedId = false;
            tex.allocatedBytes = 0;
        }
        const uint64_t incoming = static_cast<uint64_t>(tex.width) * tex.height * 4u;
        const bool reuseStorage = (tex.id != 0 && tex.allocatedBytes == incoming);
        reserveTexture(tex, incoming);
        if (!tex.id)
            g.GenTextures(1, &tex.id);
        if (!reuseStorage)
            forgetTexture(tex.id);
        bindTex2D(0u, tex.id);
        g.PixelStorei(kUnpackAlignment, 4);
        if (reuseStorage)
        {
            ++textureReuses;
            g.TexSubImage2D(kTexture2D, 0, 0, 0, tex.width, tex.height, kRgba, kUnsignedByte, pixels.data());
        }
        else
        {
            g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), tex.width, tex.height, 0, kRgba, kUnsignedByte, pixels.data());
        }
        tex.hasMipmaps = false;
        tex.valid = true;
        if (textures.size() > 6000u)
            evictOld();
        return tex;
    }

    // Texels of a direct-colour texture read from GS memory with the swizzle tables, alpha expanded by TEXA like the GS
    // texture unit (CT24: TA0 / AEM, CT16: TA0/TA1 by the alpha bit).
    void decodeDirect(const GSDrawState &s, std::vector<uint32_t> &out)
    {
        const GSTex0Reg &t = s.context.tex0;
        const GSSwizzle::Format &f = GSSwizzle::GetFormat(t.psm);
        const uint32_t w = std::max<uint32_t>(1u, s.textureWidth), h = std::max<uint32_t>(1u, s.textureHeight);
        const bool sixteen = f.kind == GSSwizzle::Kind::Bits16;
        if (!vram || !f.table || !(sixteen || f.kind == GSSwizzle::Kind::Bits32 || f.kind == GSSwizzle::Kind::Bits24))
        {
            store.DecodeTextureRgba(s, out); // formats without a direct layout (none seen in this game)
            return;
        }
        out.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0; y < h; ++y)
        {
            uint32_t *line = out.data() + static_cast<size_t>(y) * w;
            // One row at a time with the format resolved once (GSMem::ReadColorRun, same page tables as GSSwizzle):
            // big direct-colour textures (CT24 views of CT32 uploads in the Aegean Sea) were decoded per texel.
            if (!GSMem::ReadColorRun(vram, t.psm, t.tbp0, t.tbw, 0u, y, w, line))
            {
                const GSSwizzle::AxisPart row = GSSwizzle::RowPart(f, t.tbp0, t.tbw, y);
                for (uint32_t x = 0; x < w; ++x)
                {
                    const GSSwizzle::Location at = GSSwizzle::Combine(f, row, GSSwizzle::ColumnPart(f, x));
                    line[x] = GSSwizzle::LoadAt(f, vram + at.byte, at.shift);
                }
            }
            for (uint32_t x = 0; x < w; ++x)
                line[x] = GSCpuInternal::applyTexa(s.texa, t.psm, sixteen ? GSCpuInternal::Rgba5551ToRgba8888(static_cast<uint16_t>(line[x])) : line[x]);
        }
        static const bool check = std::getenv("GOW_GS_TEXCHECK") != nullptr;
        if (check)
        {
            static int mismatches = 0, checked = 0;
            for (uint32_t y = 0; y < h; ++y)
            {
                const GSSwizzle::AxisPart row = GSSwizzle::RowPart(f, t.tbp0, t.tbw, y);
                for (uint32_t x = 0; x < w; ++x)
                {
                    const GSSwizzle::Location at = GSSwizzle::Combine(f, row, GSSwizzle::ColumnPart(f, x));
                    const uint32_t raw = GSSwizzle::LoadAt(f, vram + at.byte, at.shift);
                    const uint32_t ref = GSCpuInternal::applyTexa(s.texa, t.psm, sixteen ? GSCpuInternal::Rgba5551ToRgba8888(static_cast<uint16_t>(raw)) : raw);
                    if (ref != out[static_cast<size_t>(y) * w + x] && mismatches++ < 20)
                        std::fprintf(stderr, "[gs-texcheck] psm=%u tbp=%x tbw=%u %ux%u at %u,%u ref=%08x run=%08x\n", t.psm, t.tbp0, t.tbw, w, h, x, y, ref, out[static_cast<size_t>(y) * w + x]);
                }
            }
            if (++checked % 200 == 0)
                std::fprintf(stderr, "[gs-texcheck] %d textures checked, %d mismatching texels\n", checked, mismatches);
        }
    }

    // Index texture of a paletted format: the raw indices, read from GS memory with the swizzle tables. Independent of
    // the CLUT, so palette changes (animated CLUTs, the same image with several palettes) cost nothing.
    Texture &indexTextureFor(const GSDrawState &s)
    {
        const GSTex0Reg &t = s.context.tex0;
        const uint32_t w = std::max<uint32_t>(1u, s.textureWidth);
        const uint32_t h = std::max<uint32_t>(1u, s.textureHeight);
        const uint64_t key = (1ull << 63) | t.tbp0 | (static_cast<uint64_t>(t.tbw) << 14) | (static_cast<uint64_t>(t.psm & 63) << 20) |
                             (static_cast<uint64_t>(w) << 26) | (static_cast<uint64_t>(h) << 38);
        Texture &tex = textures[key];
        tex.lastUse = ++useCounter;
        if (tex.valid)
        {
            ++stats.texHits;
            return tex;
        }
        const uint32_t blkLo = t.tbp0;
        const uint32_t blkHi = t.tbp0 + spanBlocks(t.psm, t.tbw, h, t.tbp0);
        uint64_t contentHash = 0;
        bool hasHash = false;
        if (vram && blkHi > blkLo)
        {
            const uint64_t lo = static_cast<uint64_t>(blkLo) * 256u;
            const uint64_t hi = std::min<uint64_t>(static_cast<uint64_t>(blkHi) * 256u, vramSize);
            if (lo < hi)
            {
                contentHash = fastHash64(vram + lo, static_cast<size_t>(hi - lo));
                hasHash = true;
            }
        }
        if (hasHash)
        {
            const uint64_t ckey = contentHash ^
                                  ((static_cast<uint64_t>(t.psm & 63) | (static_cast<uint64_t>(t.tbw) << 8) |
                                    (static_cast<uint64_t>(w) << 16) | (static_cast<uint64_t>(h) << 32) |
                                    (static_cast<uint64_t>(t.tbp0 & 31u) << 48)) * 0x9E3779B97F4A7C15ull);
            auto it = indexContentCache.find(ckey);
            if (it != indexContentCache.end() && it->second.id != 0)
            {
                if (tex.id && !tex.sharedId)
                {
                    if (tex.allocatedBytes)
                    {
                        textureBytes -= tex.allocatedBytes;
                        tex.allocatedBytes = 0;
                    }
                    forgetTexture(tex.id);
                    gl().DeleteTextures(1, &tex.id);
                }
                it->second.lastUse = useCounter;
                tex.id = it->second.id;
                tex.width = w;
                tex.height = h;
                tex.blockLo = blkLo;
                tex.blockHi = blkHi;
                tex.srcHash = contentHash;
                tex.srcHashed = true;
                tex.pixelHash = it->second.pixelHash;
                tex.pixelHashed = (tex.pixelHash != 0u);
                tex.sharedId = true;
                tex.valid = true;
                ++stats.texHits;
                ++stats.texReuse;
                return tex;
            }
        }
        ++stats.texDecodes;
        classifyTexture(s);
        tex.width = w;
        tex.height = h;
        std::vector<uint8_t> indices(static_cast<size_t>(tex.width) * tex.height);
        for (uint32_t y = 0; y < tex.height; ++y)
            GSMem::ReadIndexRun(vram, t.psm, t.tbp0, t.tbw, 0u, y, tex.width,
                                indices.data() + static_cast<size_t>(y) * tex.width);
        const uint64_t idxHash = fastHash64(indices.data(), indices.size());
        tex.pixelHash = idxHash;
        tex.pixelHashed = true;
        static const long idxDumpTbp = std::getenv("GOW_GS_HW_PALDUMP") ? std::strtol(std::getenv("GOW_GS_HW_PALDUMP"), nullptr, 16) : -1;
        static int idxDumped = 0;
        static const int idxDumpMax = std::getenv("GOW_GS_HW_PALDUMPMAX") ? std::atoi(std::getenv("GOW_GS_HW_PALDUMPMAX")) : 4;
        if (idxDumpTbp >= 0 && static_cast<long>(t.tbp0) == idxDumpTbp && idxDumped < idxDumpMax)
        {
            ++idxDumped;
            uint32_t hist[256] = {};
            for (uint8_t i : indices)
                ++hist[i];
            uint32_t pageHash = 2166136261u;
            for (uint32_t i = 0; i < 8192u; ++i)
                pageHash = (pageHash ^ vram[static_cast<size_t>(t.tbp0) * 256u + i]) * 16777619u;
            std::fprintf(stderr, "[gs-hw-idx] tbp=%x page hash %08x %ux%u psm=%u tbw=%u (index:count)", t.tbp0, pageHash, tex.width, tex.height, t.psm, t.tbw);
            for (int i = 0; i < 256; ++i)
                if (hist[i])
                    std::fprintf(stderr, " %d:%u", i, hist[i]);
            std::fprintf(stderr, "\n");
            char name[64];
            std::snprintf(name, sizeof(name), "gs_hw_idx_%d_tbp%x_%ux%u.pgm", idxDumped, t.tbp0, tex.width, tex.height);
            if (FILE *f = std::fopen(name, "wb"))
            {
                std::fprintf(f, "P5 %u %u 255 ", tex.width, tex.height);
                std::fwrite(indices.data(), 1, indices.size(), f);
                std::fclose(f);
            }
        }
        tex.blockLo = blkLo;
        tex.blockHi = blkHi;
        const Api &g = gl();
        GLuint glId = 0;
        if (hasHash)
        {
            if (indexContentCache.size() >= 512u)
            {
                auto oldest = indexContentCache.begin();
                for (auto it = indexContentCache.begin(); it != indexContentCache.end(); ++it)
                    if (it->second.lastUse < oldest->second.lastUse)
                        oldest = it;
                if (oldest->second.id)
                {
                    const GLuint deadId = oldest->second.id;
                    for (auto &kv : textures)
                        if (kv.second.sharedId && kv.second.id == deadId)
                        {
                            kv.second.id = 0;
                            kv.second.valid = false;
                        }
                    forgetTexture(deadId);
                    g.DeleteTextures(1, &deadId);
                }
                indexContentCache.erase(oldest);
            }
            if (tex.id && !tex.sharedId)
            {
                if (tex.allocatedBytes)
                {
                    textureBytes -= tex.allocatedBytes;
                    tex.allocatedBytes = 0;
                }
                forgetTexture(tex.id);
                g.DeleteTextures(1, &tex.id);
            }
            g.GenTextures(1, &glId);
            forgetTexture(glId);
            tex.id = glId;
            tex.sharedId = true;
            tex.srcHash = contentHash;
            tex.srcHashed = true;
            const uint64_t ckey = contentHash ^
                                  ((static_cast<uint64_t>(t.psm & 63) | (static_cast<uint64_t>(t.tbw) << 8) |
                                    (static_cast<uint64_t>(w) << 16) | (static_cast<uint64_t>(h) << 32) |
                                    (static_cast<uint64_t>(t.tbp0 & 31u) << 48)) * 0x9E3779B97F4A7C15ull);
            indexContentCache[ckey] = {glId, useCounter, idxHash};
            bindTex2D(0u, glId);
            g.PixelStorei(kUnpackAlignment, 1);
            g.TexImage2D(kTexture2D, 0, 0x8229 /*R8*/, tex.width, tex.height, 0, 0x1903 /*RED*/, kUnsignedByte, indices.data());
        }
        else
        {
            if (tex.sharedId)
            {
                tex.id = 0;
                tex.sharedId = false;
                tex.allocatedBytes = 0;
            }
            const uint64_t incoming = static_cast<uint64_t>(tex.width) * tex.height;
            const bool reuseStorage = (tex.id != 0 && tex.allocatedBytes == incoming);
            reserveTexture(tex, incoming);
            if (!tex.id)
                g.GenTextures(1, &tex.id);
            glId = tex.id;
            if (!reuseStorage)
                forgetTexture(glId);
            g.BindTexture(kTexture2D, glId);
            if (activeTexUnit < 8u)
                boundTex2D[activeTexUnit] = glId;
            g.PixelStorei(kUnpackAlignment, 1);
            if (reuseStorage)
            {
                ++textureReuses;
                g.TexSubImage2D(kTexture2D, 0, 0, 0, tex.width, tex.height, 0x1903 /*RED*/, kUnsignedByte, indices.data());
            }
            else
            {
                g.TexImage2D(kTexture2D, 0, 0x8229 /*R8*/, tex.width, tex.height, 0, 0x1903 /*RED*/, kUnsignedByte, indices.data());
            }
        }
        g.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
        g.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
        tex.valid = true;
        if (textures.size() > 6000u)
            evictOld();
        return tex;
    }

    // 256x1 RGBA palette of the current CLUT as the draw reads it (format, offset, TEXA alpha)
    struct PaletteEntry
    {
        GLuint id = 0;
        uint64_t rgbaHash = 0;
        std::array<uint32_t, 256> colors{};
    };
    std::unordered_map<uint64_t, PaletteEntry> palettes;
    const PaletteEntry &paletteFor(const GSDrawState &s)
    {
        const GSTex0Reg &t = s.context.tex0;
        uint64_t key = clutHash;
        key = key * 1099511628211ull ^ (t.cpsm | (t.csm << 8) | (t.csa << 16) | (static_cast<uint64_t>(t.psm & 63) << 24));
        key = key * 1099511628211ull ^ (static_cast<uint64_t>(s.texa.ta0) | (static_cast<uint64_t>(s.texa.ta1) << 8) | (static_cast<uint64_t>(s.texa.aem) << 16));
        // GOW_GS_HW_PALDUMP=<tbp hex>: debug, print the palette of each CLUT (cbp) the draws textured from that block use (rgba per entry)
        static const long palDumpTbp = std::getenv("GOW_GS_HW_PALDUMP") ? std::strtol(std::getenv("GOW_GS_HW_PALDUMP"), nullptr, 16) : -1;
        static std::vector<uint32_t> palDumpedCbp; // one dump per CLUT address
        if (palDumpTbp >= 0 && static_cast<long>(t.tbp0) == palDumpTbp && palDumpedCbp.size() < 8 &&
            std::find(palDumpedCbp.begin(), palDumpedCbp.end(), t.cbp) == palDumpedCbp.end())
        {
            palDumpedCbp.push_back(t.cbp);
            uint32_t colors[256];
            store.BuildPalette(s, colors);
            std::fprintf(stderr, "[gs-hw-pal] tbp=%x cbp=%x cpsm=%u csm=%u csa=%u:", t.tbp0, t.cbp, t.cpsm, t.csm, t.csa);
            for (int i = 0; i < 256; ++i)
                std::fprintf(stderr, "%s%08x", (i % 16) ? " " : "\n  ", colors[i]);
            std::fprintf(stderr, "\n");
        }
        const auto it = palettes.find(key);
        if (it != palettes.end())
            return it->second;
        const Api &g = gl();
        if (palettes.size() > 4096u)
        {
            for (auto &kv : palettes)
            {
                forgetTexture(kv.second.id);
                g.DeleteTextures(1, &kv.second.id);
            }
            palettes.clear();
        }
        PaletteEntry &pe = palettes[key];
        store.BuildPalette(s, pe.colors.data());
        pe.rgbaHash = fastHash64(reinterpret_cast<const uint8_t *>(pe.colors.data()), sizeof(pe.colors));
        GLuint id = 0;
        g.GenTextures(1, &id);
        forgetTexture(id);
        g.BindTexture(kTexture2D, id);
        if (activeTexUnit < 8u)
            boundTex2D[activeTexUnit] = id;
        g.PixelStorei(kUnpackAlignment, 4);
        g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), 256, 1, 0, kRgba, kUnsignedByte, pe.colors.data());
        g.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
        g.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
        pe.id = id;
        return pe;
    }

    bool textureSourceUnchanged(Texture &tex)
    {
        if (!vram || tex.blockHi <= tex.blockLo || !tex.id)
            return false;
        const uint64_t lo = static_cast<uint64_t>(tex.blockLo) * 256u;
        const uint64_t hi = std::min<uint64_t>(static_cast<uint64_t>(tex.blockHi) * 256u, vramSize);
        if (lo >= hi)
            return false;
        const uint64_t h = fastHash64(vram + lo, static_cast<size_t>(hi - lo));
        if (tex.srcHashed && h == tex.srcHash)
        {
            tex.valid = true;
            ++stats.texReuse;
            return true;
        }
        tex.srcHash = h;
        tex.srcHashed = true;
        return false;
    }

    void reserveTexture(Texture &active, uint64_t incoming)
    {
        const Api &g = gl();
        if (active.allocatedBytes)
        {
            textureBytes -= active.allocatedBytes;
            active.allocatedBytes = 0;
        }
        const uint64_t available = incoming < kTextureBudget ? (kTextureBudget - incoming) : 0u;
        while (textureBytes > available)
        {
            auto oldest = textures.end();
            for (auto it = textures.begin(); it != textures.end(); ++it)
            {
                if (&it->second != &active && it->second.allocatedBytes && !it->second.sharedId &&
                    (oldest == textures.end() || it->second.lastUse < oldest->second.lastUse))
                {
                    oldest = it;
                }
            }
            if (oldest == textures.end())
                break;
            textureBytes -= oldest->second.allocatedBytes;
            ++textureEvictions;
            if (oldest->second.id && !oldest->second.sharedId)
            {
                forgetTexture(oldest->second.id);
                g.DeleteTextures(1, &oldest->second.id);
            }
            textures.erase(oldest);
        }
        active.allocatedBytes = incoming;
        textureBytes += incoming;
    }

    void evictOld()
    {
        const Api &g = gl();
        for (auto it = textures.begin(); it != textures.end();)
        {
            if (it->second.lastUse + 3000u < useCounter)
            {
                if (it->second.allocatedBytes)
                {
                    textureBytes -= it->second.allocatedBytes;
                    ++textureEvictions;
                }
                if (it->second.id && !it->second.sharedId)
                {
                    forgetTexture(it->second.id);
                    g.DeleteTextures(1, &it->second.id);
                }
                it = textures.erase(it);
            }
            else
                ++it;
        }
    }

    void invalidateBlocks(uint32_t lo, uint32_t hi)
    {
        for (auto &kv : textures)
        {
            Texture &t = kv.second;
            if (t.valid && t.blockLo < hi && lo < t.blockHi)
                t.valid = false;
        }
    }

    // The render target whose memory range holds the texture's first block (and was not overwritten by an upload since).
    // Formats that live only in bits 24-31 (T8H, T4HL, T4HH) are never written by a 24 bit target (CT24 colour, Z24): the
    // game keeps uploaded textures there, so such a target is not their source.
    RenderTarget *findReinterpretSource(uint32_t tbp, uint8_t tpsm)
    {
        const bool highByte = tpsm == GS_PSM_T8H || tpsm == GS_PSM_T4HL || tpsm == GS_PSM_T4HH;
        for (RenderTarget &t : targets)
        {
            if (t.usedW == 0u || (highByte && t.psm == GS_PSM_CT24))
                continue;
            const uint32_t tlo = t.fbp * 32u, thi = tlo + spanBlocks(t.psm, t.activeFbw, t.usedH);
            if (tbp < tlo || tbp >= thi)
                continue;
            if (uploadedSinceDraw(t, tbp) || overwrittenByDepth(t))
                continue;
            return &t;
        }
        return nullptr;
    }

    // True when the game uploaded new pixels at `tbp` after the target's last draw: the memory then holds the upload,
    // not the target's picture (e.g. FMV frames uploaded where a temporary target lived), so the texture comes from
    // the store.
    // True when another target's depth buffer lives in this target's memory (ZBP == its FBP) and was written after this
    // target's last colour draw: the memory then holds Z, not the colour picture. Example: the movie player draws its
    // pictures into fbp 104, which is the gameplay Z buffer; after the movie the depth writes replace them, and the
    // game's passes that read the Z memory as PSMCT24 (fog/DOF strips into fbp 320) must not see the old movie frame.
    // zzz-331: the target to show for a displayed FBP when movie players double-buffer or draw over a sub-page.
    RenderTarget *displayTarget(uint32_t fbp)
    {
        RenderTarget *rt = findTarget(fbp);
        const uint64_t staleBefore = presentSeqs[presentSeqIndex];
        if (rt && rt->lastDrawSeq > staleBefore)
            return rt;
        const uint32_t block = fbp * 32u;
        RenderTarget *newest = nullptr;
        for (RenderTarget &t : targets)
        {
            if (&t == rt || t.usedW == 0u || t.usedH == 0u || t.fbp >= fbp || overwrittenByDepth(t))
                continue;
            const uint32_t lo = t.fbp * 32u, hi = lo + spanBlocks(t.psm, t.activeFbw, t.usedH);
            if (block < lo || block >= hi || t.lastDrawSeq <= staleBefore || (rt && t.lastDrawSeq <= rt->lastDrawSeq))
                continue;
            if (!newest || t.lastDrawSeq > newest->lastDrawSeq)
                newest = &t;
        }
        if (!newest)
            return rt;
        ++staleDisplaySubstitutions;
        staleDisplayFbp = fbp;
        staleDisplaySource = newest->fbp;
        return newest;
    }

    bool overwrittenByDepth(const RenderTarget &t) const
    {
        for (const RenderTarget &o : targets)
            if (&o != &t && o.depth && o.zbp == t.fbp && o.lastDepthSeq > t.lastDrawSeq)
                return true;
        return false;
    }

    bool uploadedSinceDraw(const RenderTarget &t, uint32_t tbp) const
    {
        uint64_t drawSeq = t.lastDrawSeq;
        if (tbp >= t.fbp * 32u)
        {
            const uint32_t relPage = (tbp / 32u) - t.fbp;
            const uint32_t bw = std::max<uint32_t>(1u, t.activeFbw);
            const uint32_t row = relPage / bw;
            const uint32_t col = relPage % bw;
            if (row < 32u)
                drawSeq = (col < 16u) ? t.pageDrawSeq[row][col] : t.rowDrawSeq[row];
        }
        if (drawSeq == 0u)
            return true;
        return tbp < 16384u && blockUploadSeq[tbp] > drawSeq;
    }

    void setupReinterpret(const GSDrawState &s, RenderTarget &rt)
    {
        const Api &g = gl();
        const GSContext &c = s.context;
        const GSSwizzle::Format &tf = GSSwizzle::GetFormat(c.tex0.psm);
        const GSSwizzle::Format &rf = GSSwizzle::GetFormat(rt.psm);
        const auto offsetOf = [&](const uint16_t *table) { const auto it = tableOffset.find(table); return it == tableOffset.end() ? 0u : it->second; };
        int kind = 3, texelBits = 8;
        switch (tf.kind)
        {
        case GSSwizzle::Kind::Bits32: kind = 0; texelBits = 32; break;
        case GSSwizzle::Kind::Bits24: kind = 1; texelBits = 24; break;
        case GSSwizzle::Kind::Bits16: kind = 2; texelBits = 16; break;
        case GSSwizzle::Kind::Bits8: kind = 3; texelBits = 8; break;
        default: kind = 3; texelBits = 4; break;
        }
        if (kind == 3)
        {
            uint32_t palette[256];
            store.BuildPalette(s, palette);
            bindTex2D(3u, paletteTex);
            g.PixelStorei(kUnpackAlignment, 4);
            g.TexSubImage2D(kTexture2D, 0, 0, 0, 256, 1, kRgba, kUnsignedByte, palette);
        }
        bindTex2D(1u, rt.color);
        applyTexFilter(kNearest, kNearest, rt.cachedMinFilter, rt.cachedMagFilter);
        bindTex2D(2u, tableTex);
        bindTex2D(0u, boundTex2D[0] == ~0u ? 0u : boundTex2D[0]);
        g.Uniform1i(locRtColor, 1);
        g.Uniform1i(locTables, 2);
        g.Uniform1i(locPalette, 3);
        g.Uniform4i(locTexFmt, tf.pageShiftX, tf.pageShiftY, tf.pixelsPerPageShift, tf.unpackedShift);
        g.Uniform4i(locTexFmt2, tf.bitOffset, texelBits, static_cast<GLint>(offsetOf(tf.table)), kind);
        const auto inv = inverseOffset.find(rt.psm);
        g.Uniform4i(locRtFmt, rf.pageShiftX, rf.pageShiftY, rf.pixelsPerPageShift, 1 << rf.unpackedShift);
        g.Uniform4i(locRtFmt2, inv == inverseOffset.end() ? 0 : static_cast<GLint>(inv->second), static_cast<GLint>(rt.fbp), static_cast<GLint>(rt.activeFbw), 0);
        g.Uniform4i(locTex0, static_cast<GLint>(c.tex0.tbp0), c.tex0.tbw, s.textureWidth, s.textureHeight);
        g.Uniform2f(locRtPx, static_cast<float>(rt.pxW), static_cast<float>(rt.pxH));
    }

    // ---- CLUT from a render target --------------------------------------------------------------------------------
    // A CLUT whose source memory a render target was drawn into is read from that target on the GPU: one pass writes the
    // raw source words (reinterpreting fetch, CPSM view of the target) into a 256x1 target, the 1 KB result goes to the
    // CLUT store. Results are cached per target version, so a target read many times per frame costs one pass.
    GLuint clutProgram = 0, clutFbo = 0, clutTex = 0, clutCoordTex = 0;
    GLint locClTables = -1, locClRtColor = -1, locClCoords = -1, locClTexFmt = -1, locClTexFmt2 = -1, locClRtFmt = -1, locClRtFmt2 = -1,
          locClTex0 = -1, locClRtPx = -1;
    std::unordered_map<uint64_t, std::vector<uint32_t>> clutCache;

    bool ensureClutProgram()
    {
        if (clutProgram)
            return true;
        const Api &g = gl();
        if (!loadOrCompileProgram("clut", {kPresentVs}, {kClutFsHead, kReinterpretSource, kClutFsMain}, clutProgram))
            return false;
        const auto loc = [&](const char *name) { return g.GetUniformLocation(clutProgram, name); };
        locClTables = loc("uTables"); locClRtColor = loc("uRtColor"); locClCoords = loc("uCoords"); locClTexFmt = loc("uTexFmt");
        locClTexFmt2 = loc("uTexFmt2"); locClRtFmt = loc("uRtFmt"); locClRtFmt2 = loc("uRtFmt2"); locClTex0 = loc("uTex0"); locClRtPx = loc("uRtPx");
        g.GenTextures(1, &clutTex);
        g.BindTexture(kTexture2D, clutTex);
        g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), 256, 1, 0, kRgba, kUnsignedByte, nullptr);
        g.GenTextures(1, &clutCoordTex);
        g.BindTexture(kTexture2D, clutCoordTex);
        g.TexImage2D(kTexture2D, 0, 0x823A /*RG16UI*/, 256, 1, 0, 0x8228 /*RG_INTEGER*/, 0x1403 /*UNSIGNED_SHORT*/, nullptr);
        g.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
        g.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
        g.GenFramebuffers(1, &clutFbo);
        g.BindFramebuffer(kFramebuffer, clutFbo);
        g.FramebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, clutTex, 0);
        return true;
    }

    bool clutFromTarget(const GSTex0Reg &tex0, uint32_t width, const uint16_t *xy, uint32_t count, uint32_t *words)
    {
        RenderTarget *rt = findReinterpretSource(tex0.cbp, tex0.cpsm);
        if (!rt || count == 0u || count > 256u || !ensureClutProgram())
            return false;
        uint64_t key = 1469598103934665603ull;
        const auto mix = [&key](uint64_t v) { key = (key ^ v) * 1099511628211ull; };
        mix(rt->fbp); mix(rt->version); mix(tex0.cbp); mix(tex0.cpsm); mix(width); mix(count);
        for (uint32_t i = 0; i < count * 2u; ++i)
            mix(xy[i]);
        if (texSrcDiag)
            ++texSources["clut-from-rt psm=" + std::to_string(rt->psm)];
        if (const auto it = clutCache.find(key); it != clutCache.end())
        {
            std::memcpy(words, it->second.data(), count * sizeof(uint32_t));
            return true;
        }
        const Api &g = gl();
        const GSSwizzle::Format &tf = GSSwizzle::GetFormat(tex0.cpsm);
        const GSSwizzle::Format &rf = GSSwizzle::GetFormat(rt->psm);
        const auto table = tableOffset.find(tf.table);
        const auto inv = inverseOffset.find(rt->psm);
        if (table == tableOffset.end() || inv == inverseOffset.end())
            return false;
        const int texelBits = tf.kind == GSSwizzle::Kind::Bits32 ? 32 : tf.kind == GSSwizzle::Kind::Bits24 ? 24 : 16;
        useProgram(clutProgram);
        bindTex2D(1u, rt->color);
        applyTexFilter(kNearest, kNearest, rt->cachedMinFilter, rt->cachedMagFilter);
        bindTex2D(2u, tableTex);
        bindTex2D(3u, clutCoordTex);
        g.PixelStorei(kUnpackAlignment, 2);
        g.TexSubImage2D(kTexture2D, 0, 0, 0, static_cast<GLsizei>(count), 1, 0x8228 /*RG_INTEGER*/, 0x1403 /*UNSIGNED_SHORT*/, xy);
        if (!stateCacheOn || activeTexUnit != 0u) { activeTexUnit = 0u; g.ActiveTexture(kTexture0); }
        g.Uniform1i(locClRtColor, 1);
        g.Uniform1i(locClTables, 2);
        g.Uniform1i(locClCoords, 3);
        g.Uniform4i(locClTexFmt, tf.pageShiftX, tf.pageShiftY, tf.pixelsPerPageShift, tf.unpackedShift);
        g.Uniform4i(locClTexFmt2, tf.bitOffset, texelBits, static_cast<GLint>(table->second), 0);
        g.Uniform4i(locClRtFmt, rf.pageShiftX, rf.pageShiftY, rf.pixelsPerPageShift, 1 << rf.unpackedShift);
        g.Uniform4i(locClRtFmt2, static_cast<GLint>(inv->second), static_cast<GLint>(rt->fbp), static_cast<GLint>(rt->fbw), 0);
        g.Uniform4i(locClTex0, static_cast<GLint>(tex0.cbp), static_cast<GLint>(width), 256, 256);
        g.Uniform2f(locClRtPx, static_cast<float>(rt->pxW), static_cast<float>(rt->pxH));
        bindFbo(clutFbo);
        setBlendOff();
        setDepthTest(false);
        setScissorTest(false);
        setColorMask(true, true, true, true);
        setViewport(static_cast<GLsizei>(count), 1);
        bindVao(presentVao);
        g.DrawArrays(kTriangles, 0, 3);
        g.PixelStorei(kPackAlignment, 4);
        g.ReadPixels(0, 0, static_cast<GLsizei>(count), 1, kRgba, kUnsignedByte, words);
        bindVao(vao);
        useProgram(program);
        g.BindBuffer(kArrayBuffer, vbo);
        if (clutCache.size() > 4096u)
            clutCache.clear();
        clutCache.emplace(key, std::vector<uint32_t>(words, words + count));
        return true;
    }

    // ---- drawing --------------------------------------------------------------------------------------------------
    static bool sameState(const GSDrawState &a, const GSDrawState &b)
    {
        return sameDrawStateFast(a, b);
    }

    static bool wrapTrianglesDisjoint(const HwVertex *a, const HwVertex *b, float sx, float sy)
    {
        const auto cross = [sx, sy](const HwVertex &p, const HwVertex &q, const HwVertex &r)
        { return ((q.x - p.x) * sx) * ((r.y - p.y) * sy) - ((q.y - p.y) * sy) * ((r.x - p.x) * sx); };
        const auto same = [](const HwVertex &p, const HwVertex &q) { return p.x == q.x && p.y == q.y; };
        const float areaA = cross(a[0], a[1], a[2]), areaB = cross(b[0], b[1], b[2]);
        if (!(areaA != 0.0f) || !(areaB != 0.0f) || !std::isfinite(areaA) || !std::isfinite(areaB))
            return false;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
            {
                const HwVertex &a0 = a[i], &a1 = a[(i + 1) % 3], &b0 = b[j], &b1 = b[(j + 1) % 3];
                if (!((same(a0, b0) && same(a1, b1)) || (same(a0, b1) && same(a1, b0))))
                    continue;
                const float ca = cross(a0, a1, a[(i + 2) % 3]), cb = cross(a0, a1, b[(j + 2) % 3]);
                if ((ca > 0.0f && cb < 0.0f) || (ca < 0.0f && cb > 0.0f))
                    return true;
            }
        constexpr float kMargin = 1.0f / 16.0f;
        const auto separates = [&](const HwVertex *t, const HwVertex *o)
        {
            for (int i = 0; i < 3; ++i)
            {
                const HwVertex &p = t[i], &q = t[(i + 1) % 3];
                const float ex = (q.x - p.x) * sx, ey = (q.y - p.y) * sy;
                const float len = std::sqrt(ex * ex + ey * ey);
                if (!(len > 0.0f))
                    continue;
                const float side = cross(p, q, t[(i + 2) % 3]) > 0.0f ? 1.0f : -1.0f;
                bool beyond = true;
                for (int k = 0; k < 3 && beyond; ++k)
                    beyond = cross(p, q, o[k]) * side <= -kMargin * len;
                if (beyond)
                    return true;
            }
            return false;
        };
        return separates(a, b) || separates(b, a);
    }

    void waitRingSegment(uint32_t segment)
    {
        GsOpScope opScope("waitRingSegment");
        const Api &g = gl();
        GLsync &fence = vertexSegmentFence[segment];
        if (!fence)
            return;
        GLenum status = g.ClientWaitSync(fence, 0, 0);
        if (status == kTimeoutExpired)
        {
            ++stats.ringStalls;
            status = g.ClientWaitSync(fence, kSyncFlushCommandsBit, 1000000000ull);
        }
        const bool complete = (status == kAlreadySignaled || status == kConditionSatisfied);
        g.DeleteSync(fence);
        fence = nullptr;
        if (!complete)
            g.Finish();
    }

    void appendVertices(const std::vector<HwVertex> &dverts)
    {
        if (dverts.empty())
            return;
        const Api &g = gl();
        const size_t bytes = dverts.size() * sizeof(HwVertex);
        g.BindVertexArray(vao);
        if (!vertexRing)
        {
            g.BindBuffer(kArrayBuffer, vbo);
            g.BufferData(kArrayBuffer, static_cast<GLsizeiptr>(bytes), dverts.data(), kStreamDraw);
            return;
        }
        const uint32_t need = static_cast<uint32_t>((bytes + 63u) & ~static_cast<size_t>(63u));
        if (need > kRingSegmentBytes)
        {
            ++stats.oversizedBatches;
            g.BindBuffer(kArrayBuffer, spillVbo);
            g.BufferData(kArrayBuffer, static_cast<GLsizeiptr>(bytes), dverts.data(), kStreamDraw);
            g.BindVertexBuffer(0, spillVbo, 0, sizeof(HwVertex));
            return;
        }
        const uint32_t segmentEnd = (vertexRingSegment + 1u) * kRingSegmentBytes;
        if (vertexRingOffset + need > segmentEnd)
        {
            if (vertexRingMap)
            {
                GLsync &left = vertexSegmentFence[vertexRingSegment];
                if (left)
                    g.DeleteSync(left);
                left = g.FenceSync(kSyncGpuCommandsComplete, 0);
                if (!left)
                    g.Finish();
            }
            vertexRingSegment = (vertexRingSegment + 1u) % kRingSegments;
            if (vertexRingSegment == 0u)
                ++stats.ringWraps;
            if (vertexRingMap)
                waitRingSegment(vertexRingSegment);
            vertexRingOffset = vertexRingSegment * kRingSegmentBytes;
        }
        if (vertexRingMap)
        {
            std::memcpy(vertexRingMap + vertexRingOffset, dverts.data(), bytes);
        }
        else
        {
            g.BindBuffer(kArrayBuffer, vbo);
            g.BufferSubData(kArrayBuffer, vertexRingOffset, static_cast<GLsizeiptr>(bytes), dverts.data());
        }
        g.BindVertexBuffer(0, vbo, vertexRingOffset, sizeof(HwVertex));
        vertexRingOffset += need;
    }

    void addVertex(const GSDrawState &s, const GSVertex &v, float u, float tv, float zmax, float dstScale)
    {
        const GSContext &c = s.context;
        if (pending.empty())
            firstRawZ = v.z;
        // The GS samples pixel (x, y) at the integer point (x, y); GL samples host pixel h at its centre h + 0.5. Shifting
        // by half a HOST pixel maps the PS2 sample of pixel x onto the centre of host pixel scale * x, so a primitive
        // covering PS2 pixels [x0, x1) covers host pixels [scale * x0, scale * x1) and its texture coordinates at host
        // pixel scale * x equal the PS2's at x. (Half a PS2 pixel moved every primitive one host pixel down and right at
        // 2x: host row/column 0 of every target stayed unpainted and each copy pass shifted the picture by a host pixel;
        // the filtered passes smeared that stale edge into the picture, the bright bar along the top and left.)
        const float half = 0.5f / dstScale;
        HwVertex h;
        h.x = v.x - static_cast<float>(c.xyoffset.ofx) / 16.0f + half;
        h.y = v.y - static_cast<float>(c.xyoffset.ofy) / 16.0f + half;
        // the Z buffer keeps only its low bits (Z24: 24, Z16: 16): a vertex Z of 1<<24 is stored as 0
        double zq = std::max(v.z, 0.0);
        if (zmax < 4294967295.0f)
        {
            if (basara::settings::fixZFighting())
            {
                const double wrapMod = (zmax < 70000.0f) ? 65536.0 : 16777216.0;
                if (zq >= wrapMod)
                    zq = std::fmod(zq, wrapMod);
            }
            else
            {
                zq = static_cast<double>(static_cast<uint64_t>(zq) & (zmax < 70000.0f ? 0xFFFFull : 0xFFFFFFull));
            }
        }
        h.z = static_cast<float>(std::min(zq / zmax, 1.0));
        h.r = v.r; h.g = v.g; h.b = v.b; h.a = v.a;
        h.s = v.s; h.t = v.t; h.q = v.q;
        h.u = u; h.v = tv;
        pending.push_back(h);
    }

    static bool family16(uint8_t psm) { return psm == GS_PSM_CT16 || psm == GS_PSM_CT16S; }

    static float zMaxFor(uint8_t zpsm)
    {
        switch (zpsm)
        {
        case 0x30: return 4294967295.0f;
        case 0x32: case 0x3A: return 65535.0f;
        default: return 16777215.0f;
        }
    }

    // ---- channel shuffles (see kShuffleFs) -------------------------------------------------------------------------
    const std::vector<uint16_t> &inverseFor(uint32_t ownerPsm)
    {
        std::vector<uint16_t> &inv = ownerInverse[ownerPsm];
        if (inv.empty())
        {
            const GSSwizzle::Format &f = GSSwizzle::GetFormat(ownerPsm);
            inv.assign(2048u, 0);
            for (uint32_t e = 0; e < 2048u; ++e)
                inv[f.table[e]] = static_cast<uint16_t>(e);
        }
        return inv;
    }

    // pixel (x, y) of a 16 bit view (psm/base/bw) -> pixel and halfword of the 32 bit owner laid out as ownerPsm at fbp/fbw
    bool viewToOwner(uint32_t viewPsm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t ownerPsm, uint32_t fbp, uint32_t fbw,
                     uint32_t &ox, uint32_t &oy, uint32_t &half)
    {
        const uint32_t byte = GSSwizzle::Locate(GSSwizzle::GetFormat(viewPsm), base, bw, x, y).byte;
        const uint32_t word = byte >> 2, first = fbp * 2048u;
        if (word < first)
            return false;
        const uint32_t rel = word - first, page = rel >> 11u, e = inverseFor(ownerPsm)[rel & 2047u];
        half = (byte >> 1) & 1u;
        ox = (page % fbw) * 64u + (e & 63u);
        oy = (page / fbw) * 32u + (e >> 6u);
        return true;
    }

    // an 8x8 unit of the view at (x, y) -> an 8x8 owner block at (ox, oy), one halfword (checked at the far corner)
    bool unitToOwner(uint32_t viewPsm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t ownerPsm, uint32_t fbp, uint32_t fbw,
                     uint32_t &ox, uint32_t &oy, uint32_t &half)
    {
        uint32_t ex, ey, eh;
        return viewToOwner(viewPsm, base, bw, x, y, ownerPsm, fbp, fbw, ox, oy, half) &&
               viewToOwner(viewPsm, base, bw, x + 7u, y + 7u, ownerPsm, fbp, fbw, ex, ey, eh) && eh == half && ex == ox + 7u && ey == oy + 7u;
    }

    static uint32_t fbmsk16(uint32_t m)
    {
        return ((m >> 3) & 0x1Fu) | ((m >> 6) & 0x3E0u) | ((m >> 9) & 0x7C00u) | ((m >> 16) & 0x8000u);
    }

    // a sprite drawn through a 16 bit view of a 32 bit target, textured from a 16 bit view of a 32 bit target or a Z buffer,
    // 8 px aligned, copying texels 1:1: queued as a channel shuffle. False = not that shape (the caller decides).
    bool tryShuffle(const GSDrawState &s, const GSPrimitiveBatch &b)
    {
        const GSContext &c = s.context;
        const uint8_t tpsm = c.tex0.psm;
        const bool zTex = tpsm == 0x32 || tpsm == 0x3A;
        if (s.prim.type != GS_PRIM_SPRITE || !s.prim.tme || !s.prim.fst || s.prim.abe || !(family16(tpsm) || zTex))
            { shuffleWhy = 1; return false; }
        if ((c.test & 1u) != 0u && ((c.test >> 1) & 7u) != 1u) // alpha test other than ALWAYS
            { shuffleWhy = 2; return false; }
        if (((c.test >> 14) & 1u) != 0u) // DATE
            { shuffleWhy = 3; return false; }
        {
            // the texture function must pass the texel through: decal, or modulate by 128
            const GSVertex &v = b.vertices[1];
            const bool identity = c.tex0.tfx == 1 || (c.tex0.tfx == 0 && v.r == 128 && v.g == 128 && v.b == 128 && (!c.tex0.tcc || v.a == 128));
            if (!identity)
                { shuffleWhy = 4; return false; }
        }
        // each byte of the halfword must be fully written or fully kept
        const uint32_t m16 = fbmsk16(c.frame.fbmsk);
        const uint32_t lowByte = m16 & 0xFFu, highByte = m16 & 0xFF00u;
        if ((lowByte != 0u && lowByte != 0xFFu) || (highByte != 0u && highByte != 0xFF00u) || m16 == 0xFFFFu)
            { shuffleWhy = 5; return false; }
        // destination owner: an existing 32 bit target at FBP, or a new one
        RenderTarget *dst = findTarget(c.frame.fbp);
        if (dst && family16(dst->psm) && dst->usedW != 0u)
            { shuffleWhy = 6; return false; }
        // source owner
        if ((c.tex0.tbp0 % 32u) != 0u)
            { shuffleWhy = 7; return false; }
        // a Z16 view reads a Z buffer, or a colour target laid out as Z (the address mapping covers both)
        RenderTarget *src = nullptr;
        bool srcDepth = false;
        if (zTex)
            for (RenderTarget &t : targets)
                if (t.depth && t.zbp == c.tex0.tbp0 / 32u && t.fbp != t.zbp)
                {
                    src = &t;
                    srcDepth = true;
                }
        if (!src)
            if (RenderTarget *t = findTarget(c.tex0.tbp0 / 32u))
                if (!family16(t->psm) && t->usedW != 0u)
                    src = t;
        if (!src)
            { shuffleWhy = 8; return false; }
        // geometry: integer, 8 px aligned rectangle, texels 1:1 at an 8 px aligned offset
        const GSVertex &a = b.vertices[0], &e = b.vertices[1];
        const float ofx = c.xyoffset.ofx / 16.0f, ofy = c.xyoffset.ofy / 16.0f;
        const float fx0 = std::min(a.x, e.x) - ofx, fx1 = std::max(a.x, e.x) - ofx, fy0 = std::min(a.y, e.y) - ofy, fy1 = std::max(a.y, e.y) - ofy;
        const auto whole = [](float v) { return std::fabs(v - std::round(v)) < 1e-3f && v >= 0.0f; };
        if (!whole(fx0) || !whole(fx1) || !whole(fy0) || !whole(fy1))
            { shuffleWhy = 9; return false; }
        const int x0 = static_cast<int>(std::lround(fx0)), x1 = static_cast<int>(std::lround(fx1));
        const int y0 = static_cast<int>(std::lround(fy0)), y1 = static_cast<int>(std::lround(fy1));
        const GSVertex &left = (a.x <= e.x) ? a : e;
        const GSVertex &top = (a.y <= e.y) ? a : e;
        const int du = static_cast<int>(std::floor(left.u / 16.0f)) - x0, dv = static_cast<int>(std::floor(top.v / 16.0f)) - y0;
        const int uSpan = static_cast<int>(std::lround(std::fabs(static_cast<float>(a.u) - static_cast<float>(e.u)) / 16.0f));
        const int vSpan = static_cast<int>(std::lround(std::fabs(static_cast<float>(a.v) - static_cast<float>(e.v)) / 16.0f));
        if (x1 <= x0 || y1 <= y0 || uSpan != x1 - x0 || vSpan != y1 - y0)
            { shuffleWhy = 10; return false; }
        // Clip 1:1 shuffle sprite to SCISSOR_1 (Basara 2 draws 256x256 CT16 shuffle sprites clipped by SCISSOR_1 to 224x128 / 256x128 strips).
        const int cx0 = std::max(x0, static_cast<int>(c.scissor.x0));
        const int cy0 = std::max(y0, static_cast<int>(c.scissor.y0));
        const int cx1 = std::min(x1, static_cast<int>(c.scissor.x1) + 1);
        const int cy1 = std::min(y1, static_cast<int>(c.scissor.y1) + 1);
        if (cx1 <= cx0 || cy1 <= cy0)
            return true; // completely clipped out by SCISSOR_1: valid GS no-op
        if (cx0 + du < 0 || cy0 + dv < 0)
            { shuffleWhy = 11; return false; }
        const bool aligned8 = (((cx0 | cx1 | cy0 | cy1 | du | dv) & 7) == 0);
        if (!dst)
        {
            // creating a target may move the others: nothing queued may point at them, src is found again
            flushShuffle();
            const size_t srcIndex = static_cast<size_t>(src - targets.data());
            dst = &target(c.frame.fbp, c.frame.fbw);
            src = &targets[srcIndex];
        }
        const uint32_t srcOwnerPsm = srcDepth ? 0x30u : 0x00u, srcFbp = srcDepth ? src->zbp : src->fbp;
        std::vector<ShuffleVertex> quads[4];
        std::vector<uint32_t> readCells, writeCells;
        uint32_t maxX = 0, maxY = 0, maxSrcX = 0, maxSrcY = 0;
        bool selfOffset = false;
        const bool selfColor = (src == dst && !srcDepth);
        auto recordBlock = [&](uint32_t bx, uint32_t by, uint32_t half, std::vector<uint32_t> &vec)
        {
            if (selfColor && bx < 256u && by < 64u)
                vec.push_back((by * 256u + bx) * 2u + (half & 1u));
        };
        bool ok8 = aligned8;
        if (ok8)
        {
            // Fast path: map every 8x8 unit; falls back to per-pixel viewToOwner if any unit splits across owner blocks
            for (int y = cy0; y < cy1 && ok8; y += 8)
                for (int x = cx0; x < cx1; x += 8)
                {
                    uint32_t dx, dy, hd, sx, sy, hs;
                    if (!unitToOwner(c.frame.psm, c.frame.fbp * 32u, c.frame.fbw, x, y, 0x00u, dst->fbp, dst->fbw, dx, dy, hd) ||
                        !unitToOwner(tpsm, c.tex0.tbp0, c.tex0.tbw, x + du, y + dv, srcOwnerPsm, srcFbp, src->fbw, sx, sy, hs))
                    {
                        ok8 = false;
                        break;
                    }
                    if (dx + 8u > dst->pxW || dy + 8u > dst->pxH || sx + 8u > src->pxW || sy + 8u > src->pxH)
                        { shuffleWhy = 13; return false; }
                    if (selfColor && (sx != dx || sy != dy))
                        selfOffset = true;
                    recordBlock(sx >> 3, sy >> 3, hs, readCells);
                    recordBlock(dx >> 3, dy >> 3, hd, writeCells);
                    const float ox = static_cast<float>(sx) - static_cast<float>(dx), oy = static_cast<float>(sy) - static_cast<float>(dy);
                    const float X0 = static_cast<float>(dx), Y0 = static_cast<float>(dy), X1 = X0 + 8.0f, Y1 = Y0 + 8.0f;
                    std::vector<ShuffleVertex> &q = quads[hs * 2u + hd];
                    q.insert(q.end(), {{X0, Y0, ox, oy}, {X1, Y0, ox, oy}, {X0, Y1, ox, oy}, {X1, Y0, ox, oy}, {X1, Y1, ox, oy}, {X0, Y1, ox, oy}});
                    maxX = std::max(maxX, dx + 8u);
                    maxY = std::max(maxY, dy + 8u);
                    maxSrcX = std::max(maxSrcX, sx + 8u);
                    maxSrcY = std::max(maxSrcY, sy + 8u);
                }
            if (!ok8)
            {
                for (auto &q : quads)
                    q.clear();
                readCells.clear();
                writeCells.clear();
                maxX = maxY = maxSrcX = maxSrcY = 0;
                selfOffset = false;
            }
        }
        if (!ok8)
        {
            if (static_cast<int64_t>(cx1 - cx0) * static_cast<int64_t>(cy1 - cy0) > 65536)
                { shuffleWhy = 11; return false; }
            // Exact per-pixel fallback for non-8px-aligned scissor strips or split blocks (coalescing contiguous horizontal runs)
            for (int y = cy0; y < cy1; ++y)
            {
                bool haveRun = false;
                uint32_t runDx0 = 0, runDx1 = 0, runDy = 0, runBucket = 0;
                int32_t runOx = 0, runOy = 0;
                auto emitRun = [&]()
                {
                    if (!haveRun)
                        return;
                    const float X0 = static_cast<float>(runDx0), Y0 = static_cast<float>(runDy);
                    const float X1 = static_cast<float>(runDx1), Y1 = Y0 + 1.0f;
                    const float ox = static_cast<float>(runOx), oy = static_cast<float>(runOy);
                    std::vector<ShuffleVertex> &q = quads[runBucket];
                    q.insert(q.end(), {{X0, Y0, ox, oy}, {X1, Y0, ox, oy}, {X0, Y1, ox, oy}, {X1, Y0, ox, oy}, {X1, Y1, ox, oy}, {X0, Y1, ox, oy}});
                    haveRun = false;
                };
                for (int x = cx0; x < cx1; ++x)
                {
                    uint32_t dx, dy, hd, sx, sy, hs;
                    if (!viewToOwner(c.frame.psm, c.frame.fbp * 32u, c.frame.fbw, static_cast<uint32_t>(x), static_cast<uint32_t>(y), 0x00u, dst->fbp, dst->fbw, dx, dy, hd) ||
                        !viewToOwner(tpsm, c.tex0.tbp0, c.tex0.tbw, static_cast<uint32_t>(x + du), static_cast<uint32_t>(y + dv), srcOwnerPsm, srcFbp, src->fbw, sx, sy, hs))
                        { shuffleWhy = 12; return false; }
                    if (dx + 1u > dst->pxW || dy + 1u > dst->pxH || sx + 1u > src->pxW || sy + 1u > src->pxH)
                        { shuffleWhy = 13; return false; }
                    if (selfColor && (sx != dx || sy != dy))
                        selfOffset = true;
                    recordBlock(sx >> 3, sy >> 3, hs, readCells);
                    recordBlock(dx >> 3, dy >> 3, hd, writeCells);
                    const uint32_t bucket = hs * 2u + hd;
                    const int32_t ox = static_cast<int32_t>(sx) - static_cast<int32_t>(dx);
                    const int32_t oy = static_cast<int32_t>(sy) - static_cast<int32_t>(dy);
                    if (haveRun && bucket == runBucket && dy == runDy && dx == runDx1 && ox == runOx && oy == runOy)
                    {
                        runDx1 = dx + 1u;
                    }
                    else
                    {
                        emitRun();
                        haveRun = true;
                        runDx0 = dx;
                        runDx1 = dx + 1u;
                        runDy = dy;
                        runBucket = bucket;
                        runOx = ox;
                        runOy = oy;
                    }
                    maxX = std::max(maxX, dx + 1u);
                    maxY = std::max(maxY, dy + 1u);
                    maxSrcX = std::max(maxSrcX, sx + 1u);
                    maxSrcY = std::max(maxSrcY, sy + 1u);
                }
                emitRun();
            }
        }
        if (havePending)
            flushPending();
        const auto sameShufflePass = [&](const GSDrawState &aState, const GSDrawState &bState)
        {
            return fbmsk16(aState.context.frame.fbmsk) == fbmsk16(bState.context.frame.fbmsk) &&
                   aState.texa.ta0 == bState.texa.ta0 &&
                   aState.texa.ta1 == bState.texa.ta1 &&
                   aState.texa.aem == bState.texa.aem &&
                   (!srcDepth || aState.context.zbuf.psm == bState.context.zbuf.psm);
        };
        bool needFlush = haveShuffle && (!sameShufflePass(shuffleState, s) || shuffleDst != dst || shuffleSrc != src || shuffleSrcZ != srcDepth);
        if (haveShuffle && !needFlush && selfColor)
        {
            for (uint32_t rc : readCells)
            {
                const uint32_t blk = rc >> 1, hbit = 1u << (rc & 1u);
                if ((shuffleWrittenHalf[blk] & hbit) != 0u)
                {
                    needFlush = true;
                    break;
                }
            }
            if (!needFlush && !(shuffleSelfOffset || selfOffset))
            {
                for (uint32_t wc : writeCells)
                {
                    const uint32_t blk = wc >> 1, hbit = 1u << (wc & 1u);
                    if ((shuffleWrittenHalf[blk] & hbit) != 0u)
                    {
                        needFlush = true;
                        break;
                    }
                }
            }
        }
        if (needFlush)
            flushShuffle();
        if (!haveShuffle)
        {
            haveShuffle = true;
            shuffleState = s;
            shuffleDst = dst;
            shuffleSrc = src;
            shuffleSrcZ = srcDepth;
        }
        if (selfOffset)
            shuffleSelfOffset = true;
        shuffleMaxSrcX = std::max(shuffleMaxSrcX, maxSrcX);
        shuffleMaxSrcY = std::max(shuffleMaxSrcY, maxSrcY);
        if (selfColor)
        {
            for (uint32_t wc : writeCells)
                shuffleWrittenHalf[wc >> 1] |= static_cast<uint8_t>(1u << (wc & 1u));
        }
        for (int i = 0; i < 4; ++i)
            shuffleQuads[i].insert(shuffleQuads[i].end(), quads[i].begin(), quads[i].end());
        dst->usedW = std::max(dst->usedW, std::min(maxX, dst->pxW));
        dst->usedH = std::max(dst->usedH, std::min(maxY, dst->pxH));
        ++stats.shuffles;
        if (statsEnabled)
        {
            static uint32_t s_shufLogCount = 0u;
            if (s_shufLogCount < 8u)
            {
                ++s_shufLogCount;
                std::fprintf(stderr,
                             "[gs-hw-shuffle] #%u pres=%d fbp=%u fbw=%u tbp=0x%x cx=%d..%d cy=%d..%d du=%d dv=%d ok8=%d selfOff=%d max=%ux%u\n",
                             s_shufLogCount, presentCount, c.frame.fbp, c.frame.fbw, c.tex0.tbp0,
                             cx0, cx1, cy0, cy1, du, dv, ok8 ? 1 : 0, selfOffset ? 1 : 0, maxX, maxY);
            }
        }
        return true;
    }

    void flushShuffle()
    {
        if (!haveShuffle)
            return;
        GsOpScope opScope("flushShuffle");
        haveShuffle = false;
        const bool selfOffset = shuffleSelfOffset;
        const uint32_t maxSrcX = shuffleMaxSrcX, maxSrcY = shuffleMaxSrcY;
        shuffleSelfOffset = false;
        shuffleMaxSrcX = 0;
        shuffleMaxSrcY = 0;
        shuffleWrittenHalf.fill(0u);
        if (!shuffleProgram)
        {
            for (auto &q : shuffleQuads)
                q.clear();
            return;
        }
        RenderTarget &dst = *shuffleDst, &src = *shuffleSrc;
        const GSContext &c = shuffleState.context;
        const Api &g = gl();
        const bool useCopyTex = (&src == &dst && !shuffleSrcZ && selfOffset);
        GLuint srcTexId = shuffleSrcZ ? src.depth : src.color;
        if (useCopyTex)
        {
            const uint32_t cw = std::min(dst.glW, std::max(1u, static_cast<uint32_t>(std::ceil(std::max(dst.usedW, maxSrcX) * dst.targetScale))));
            const uint32_t ch = std::min(dst.glH, std::max(1u, static_cast<uint32_t>(std::ceil(std::max(dst.usedH, maxSrcY) * dst.targetScale))));
            if (!shuffleCopyTex || shuffleCopyW < dst.glW || shuffleCopyH < dst.glH)
            {
                const uint32_t nw = std::max(shuffleCopyW, dst.glW);
                const uint32_t nh = std::max(shuffleCopyH, dst.glH);
                if (shuffleCopyTex)
                {
                    forgetTexture(shuffleCopyTex);
                    g.DeleteTextures(1, &shuffleCopyTex);
                }
                g.GenTextures(1, &shuffleCopyTex);
                forgetTexture(shuffleCopyTex);
                bindTex2D(0u, shuffleCopyTex);
                g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), static_cast<GLsizei>(nw), static_cast<GLsizei>(nh), 0, kRgba, kUnsignedByte, nullptr);
                g.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
                g.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
                g.TexParameteri(kTexture2D, kTextureWrapS, kClampToEdge);
                g.TexParameteri(kTexture2D, kTextureWrapT, kClampToEdge);
                shuffleCopyW = nw;
                shuffleCopyH = nh;
            }
            if (g.CopyImageSubData)
            {
                GsOpScope copyOp("flushShuffle:CopyImageSubData");
                g.CopyImageSubData(dst.color, kTexture2D, 0, 0, 0, 0,
                                   shuffleCopyTex, kTexture2D, 0, 0, 0, 0,
                                   static_cast<GLsizei>(cw), static_cast<GLsizei>(ch), 1);
            }
            else if (g.BlitFramebuffer)
            {
                if (!shuffleCopyFbo)
                    g.GenFramebuffers(1, &shuffleCopyFbo);
                g.BindFramebuffer(kReadFramebuffer, dst.fbo);
                g.BindFramebuffer(kDrawFramebuffer, shuffleCopyFbo);
                g.FramebufferTexture2D(kDrawFramebuffer, kColorAttachment0, kTexture2D, shuffleCopyTex, 0);
                setScissorTest(false);
                g.BlitFramebuffer(0, 0, static_cast<GLint>(cw), static_cast<GLint>(ch),
                                  0, 0, static_cast<GLint>(cw), static_cast<GLint>(ch),
                                  kColorBufferBit, kNearest);
                boundFbo = ~0u;
            }
            srcTexId = shuffleCopyTex;
        }
        ++dst.version;
        dst.lastDrawSeq = ++writeSeq;
        for (uint32_t r = 0; r < 32u; ++r)
        {
            dst.rowDrawSeq[r] = dst.lastDrawSeq;
            for (uint32_t col = 0; col < 16u; ++col)
                dst.pageDrawSeq[r][col] = dst.lastDrawSeq;
        }
        const uint32_t m16 = fbmsk16(c.frame.fbmsk);
        const GLboolean lo = (m16 & 0xFFu) == 0u ? kTrue : kFalse, hi = (m16 & 0xFF00u) == 0u ? kTrue : kFalse;
        bindFbo(dst.fbo);
        setViewport(dst.glW, dst.glH);
        setScissorTest(false);
        setBlendOff();
        setDepthTest(false);
        setDepthMask(false);
        useProgram(shuffleProgram);
        bindTex2D(0u, srcTexId);
        g.Uniform1i(locShSrc, 0);
        g.Uniform1i(locShSrcZ, shuffleSrcZ ? 1 : 0);
        g.Uniform1f(locShZMax, zMaxFor(c.zbuf.psm));
        g.Uniform1f(locShScale, dst.targetScale);
        g.Uniform1f(locShSrcScale, src.targetScale);
        g.Uniform4i(locShTexa, shuffleState.texa.ta0 >> 7, shuffleState.texa.ta1 >> 7, shuffleState.texa.aem ? 1 : 0, 0);
        g.Uniform2f(locShInvSize, 1.0f / dst.pxW, 1.0f / dst.pxH);
        bindVao(shuffleVao);
        if (!shuffleRing)
            g.BindBuffer(kArrayBuffer, shuffleVbo);
        for (uint32_t i = 0; i < 4; ++i)
        {
            std::vector<ShuffleVertex> &q = shuffleQuads[i];
            if (q.empty())
                continue;
            if (&src == &dst && !shuffleSrcZ && !useCopyTex)
            {
                if (g.TextureBarrier)
                    g.TextureBarrier();
                else
                    g.Flush();
                ++stats.barriers;
            }
            const uint32_t hs = i >> 1, hd = i & 1u;
            g.Uniform1i(locShHs, static_cast<GLint>(hs));
            g.Uniform1i(locShHd, static_cast<GLint>(hd));
            setColorMask(hd == 0u ? (lo != kFalse) : false, hd == 0u ? (hi != kFalse) : false, hd == 1u ? (lo != kFalse) : false, hd == 1u ? (hi != kFalse) : false);
            const size_t bytes = q.size() * sizeof(ShuffleVertex);
            if (shuffleRing && shuffleRingMap)
            {
                const uint32_t need = static_cast<uint32_t>((bytes + 63u) & ~static_cast<size_t>(63u));
                if (need > kShuffleRingSegmentBytes)
                {
                    ++stats.oversizedBatches;
                    g.BindBuffer(kArrayBuffer, spillVbo);
                    g.BufferData(kArrayBuffer, static_cast<GLsizeiptr>(bytes), q.data(), kStreamDraw);
                    g.BindVertexBuffer(0, spillVbo, 0, sizeof(ShuffleVertex));
                }
                else
                {
                    const uint32_t segmentEnd = (shuffleRingSegment + 1u) * kShuffleRingSegmentBytes;
                    if (shuffleRingOffset + need > segmentEnd)
                    {
                        GLsync &left = shuffleSegmentFence[shuffleRingSegment];
                        if (left)
                            g.DeleteSync(left);
                        left = g.FenceSync(kSyncGpuCommandsComplete, 0);
                        if (!left)
                            g.Finish();
                        shuffleRingSegment = (shuffleRingSegment + 1u) % kShuffleRingSegments;
                        GLsync &fence = shuffleSegmentFence[shuffleRingSegment];
                        if (fence)
                        {
                            GLenum status = g.ClientWaitSync(fence, 0, 0);
                            if (status == kTimeoutExpired)
                            {
                                ++stats.ringStalls;
                                status = g.ClientWaitSync(fence, kSyncFlushCommandsBit, 1000000000ull);
                            }
                            const bool complete = (status == kAlreadySignaled || status == kConditionSatisfied);
                            g.DeleteSync(fence);
                            fence = nullptr;
                            if (!complete)
                                g.Finish();
                        }
                        shuffleRingOffset = shuffleRingSegment * kShuffleRingSegmentBytes;
                    }
                    std::memcpy(shuffleRingMap + shuffleRingOffset, q.data(), bytes);
                    g.BindVertexBuffer(0, shuffleVbo, shuffleRingOffset, sizeof(ShuffleVertex));
                    shuffleRingOffset += need;
                }
            }
            else
            {
                GsOpScope bufOp("flushShuffle:BufferData");
                g.BufferData(kArrayBuffer, static_cast<GLsizeiptr>(bytes), q.data(), kStreamDraw);
            }
            {
                GsOpScope drawOp("flushShuffle:DrawArrays");
                g.DrawArrays(kTriangles, 0, static_cast<GLsizei>(q.size()));
            }
            q.clear();
        }
        setColorMask(true, true, true, true);
        bindVao(vao);
        g.BindBuffer(kArrayBuffer, vbo);
        ++stats.batches;
    }

    // GOW_GS_HW_DUMP window: skipped batches are listed in order with the drawn ones
    void dumpSkipped(const GSDrawState &s, const GSPrimitiveBatch &b, const char *why)
    {
        if (stats.lastSkipReason.empty())
        {
            const GSContext &c = s.context;
            char desc[256]{};
            std::snprintf(desc,
                          sizeof(desc),
                          "%s pres=%d prim=%d fbp=%u fpsm=0x%x tbp=0x%x tpsm=0x%x alpha=0x%llx test=0x%llx",
                          why ? why : "?",
                          presentCount,
                          static_cast<int>(s.prim.type),
                          c.frame.fbp,
                          c.frame.psm,
                          c.tex0.tbp0,
                          c.tex0.psm,
                          static_cast<unsigned long long>(c.alpha),
                          static_cast<unsigned long long>(c.test));
            stats.lastSkipReason = desc;
        }
        if (dumpPresents < 0 || presentCount < dumpPresents || presentCount >= dumpPresents + 3 || dumped >= dumpMax)
            return;
        flushPending();
        ++dumped;
        dumpAfterSkip = true;
        const GSContext &c = s.context;
        const GSVertex &v0 = b.vertices[0], &v1 = b.vertices[1];
        std::fprintf(stderr,
                     "[gs-hw-skip] #%d %s why=%d prim=%d fbp=%u fbw=%u fpsm=%u fbmsk=%x zbp=%x zmsk=%d tme=%d tbp=%x tbw=%u tpsm=%u %ux%u cbp=%x test=%llx alpha=%llx abe=%d v0=(%.1f,%.1f uv=%u,%u col=%u,%u,%u,%u) v1=(%.1f,%.1f uv=%u,%u) scis=%u-%u,%u-%u\n",
                     dumped, why, shuffleWhy, static_cast<int>(s.prim.type), c.frame.fbp, c.frame.fbw, c.frame.psm, c.frame.fbmsk, c.zbuf.zbp, c.zbuf.zmask ? 1 : 0,
                     s.prim.tme ? 1 : 0, c.tex0.tbp0, c.tex0.tbw, c.tex0.psm, s.textureWidth, s.textureHeight, c.tex0.cbp,
                     (unsigned long long)c.test, (unsigned long long)c.alpha, s.prim.abe ? 1 : 0,
                     v0.x, v0.y, v0.u, v0.v, (unsigned)v0.r, (unsigned)v0.g, (unsigned)v0.b, (unsigned)v0.a, v1.x, v1.y, v1.u, v1.v,
                     c.scissor.x0, c.scissor.x1, c.scissor.y0, c.scissor.y1);
    }

    void submit(const GSPrimitiveBatch &b)
    {
        const GSDrawState &s = b.state;
        const GSPrimType type = s.prim.type;
        const bool point = type == GS_PRIM_POINT;
        const bool tri = type == GS_PRIM_TRIANGLE || type == GS_PRIM_TRISTRIP || type == GS_PRIM_TRIFAN;
        const bool sprite = type == GS_PRIM_SPRITE;
        const bool line = type == GS_PRIM_LINE || type == GS_PRIM_LINESTRIP;
        if ((!point && !tri && !sprite && !line) || (point && b.vertexCount < 1u))
        {
            ++stats.skippedPrim;
            dumpSkipped(s, b, "prim");
            return;
        }
        const uint8_t fpsm = s.context.frame.psm;
        uint32_t markerSlot = 0u;
        const bool collapsedSprite =
            sprite && b.vertexCount >= 2u &&
            std::fabs(b.vertices[0].x - b.vertices[1].x) < 0.05f &&
            std::fabs(b.vertices[0].y - b.vertices[1].y) < 0.05f;
        const bool collapsedTri =
            tri && b.vertexCount >= 3u &&
            std::fabs(b.vertices[0].x - b.vertices[1].x) < 0.05f &&
            std::fabs(b.vertices[0].y - b.vertices[1].y) < 0.05f &&
            std::fabs(b.vertices[0].x - b.vertices[2].x) < 0.05f &&
            std::fabs(b.vertices[0].y - b.vertices[2].y) < 0.05f;
        if ((collapsedSprite || collapsedTri) &&
            basara::text_bridge::tryDecodeMarkerRgba(
                b.vertices[0].r, b.vertices[0].g, b.vertices[0].b, b.vertices[0].a, markerSlot))
        {
            flushShuffle();
            flushPending();
            if (fpsm != GS_PSM_CT32 && fpsm != GS_PSM_CT24 && fpsm != GS_PSM_CT16 && fpsm != GS_PSM_CT16S)
                return;
            frameSawTextMarkers = true;
            basara::text_bridge::DrawTextCmd cmd;
            if (!basara::text_bridge::tryAcquireForGs(markerSlot, cmd))
                return;
            if (!ensure())
                return;
            const GSContext &c = s.context;
            RenderTarget &rt = target(c.frame.fbp, c.frame.fbw);
            attachDepth(rt, c.zbuf.zbp);
            rt.psm = c.frame.psm;
            rt.lastOfyMod16 = static_cast<uint8_t>(c.xyoffset.ofy & 0xFu);
            const int sx0 = c.scissor.x0;
            const int sy0 = c.scissor.y0;
            const int sw = std::max(0, static_cast<int>(c.scissor.x1) - sx0 + 1);
            const int sh = std::max(0, static_cast<int>(c.scissor.y1) - sy0 + 1);
            if (sw <= 0 || sh <= 0)
                return;
            ++rt.version;
            rt.lastDrawSeq = ++writeSeq;
            rt.usedW = std::max<uint32_t>(rt.usedW, std::min<uint32_t>(c.scissor.x1 + 1u, rt.pxW));
            rt.usedH = std::max<uint32_t>(rt.usedH, std::min<uint32_t>(c.scissor.y1 + 1u, rt.pxH));

            const float dstScale = rt.targetScale;
            const float displayFieldH = (lastPresentedFieldH > 260u || c.scissor.y1 > 260u) ? 448.0f : 224.0f;
            const bool hud43 = basara::settings::isHud43Active() && !hudFullScreenOverlay;
            const float hudXScale = basara::settings::widescreenHorizontalScale();
            const float fieldOfxGsPx = static_cast<float>(c.xyoffset.ofx & 0xFu) / 16.0f;
            const float fieldOfyGsPx = static_cast<float>(c.xyoffset.ofy & 0xFu) / 16.0f;

            basaraTextGl.drawCmd(
                gl(), cmd,
                static_cast<float>(rt.pxW),
                static_cast<float>(rt.pxH),
                displayFieldH,
                hud43,
                hudXScale,
                fieldOfxGsPx,
                fieldOfyGsPx,
                [&](GLuint progId, GLuint vaoId, GLuint texId)
                {
                    bindFbo(rt.fbo);
                    setViewport(rt.glW, rt.glH);
                    setScissorTest(true);
                    if (hud43 && (sx0 > 0 || static_cast<int>(c.scissor.x1) + 1 < static_cast<int>(rt.pxW)))
                    {
                        const float centerX = static_cast<float>(rt.pxW) * 0.5f;
                        const float nsx0 = centerX + (static_cast<float>(sx0) - centerX) * hudXScale;
                        const float nsx1 = centerX + (static_cast<float>(c.scissor.x1) + 1.0f - centerX) * hudXScale;
                        setScissorRect(static_cast<GLint>(std::floor(nsx0 * dstScale)),
                                       static_cast<GLint>(std::floor(sy0 * dstScale)),
                                       static_cast<GLsizei>(std::ceil(std::max(0.0f, nsx1 - nsx0) * dstScale)),
                                       static_cast<GLsizei>(std::ceil(sh * dstScale)));
                    }
                    else
                    {
                        setScissorRect(static_cast<GLint>(std::floor(sx0 * dstScale)),
                                       static_cast<GLint>(std::floor(sy0 * dstScale)),
                                       static_cast<GLsizei>(std::ceil(sw * dstScale)),
                                       static_cast<GLsizei>(std::ceil(sh * dstScale)));
                    }
                    setDepthTest(false);
                    setDepthMask(false);
                    setColorMask(true, true, true, false);
                    setBlendFuncEq(kFuncAdd, kFuncAdd, kSrc1Alpha, kOneMinusSrc1Alpha, kOne, kZero);
                    useProgram(progId);
                    bindVao(vaoId);
                    bindTex2D(0u, texId);
                });
            invalidateGlState();
            return;
        }
        if (family16(fpsm) && tryShuffle(s, b))
            return;
        flushShuffle();
        if (fpsm != GS_PSM_CT32 && fpsm != GS_PSM_CT24 && fpsm != GS_PSM_CT16 && fpsm != GS_PSM_CT16S)
        {
            ++stats.skippedPsm;
            dumpSkipped(s, b, "fpsm");
            if (statsEnabled)
            {
                static uint32_t s_fpsmLogCount = 0u;
                if (s_fpsmLogCount < 24u)
                {
                    ++s_fpsmLogCount;
                    const GSContext &c = s.context;
                    std::fprintf(stderr,
                                 "[gs-hw-skip-psm] branch=fpsm #%u pres=%d prim=%d fbp=%u fbw=%u fpsm=0x%x fbmsk=0x%x zbp=0x%x zmsk=%d tme=%d tbp=0x%x tbw=%u tpsm=0x%x %ux%u abe=%d alpha=0x%llx test=0x%llx colclamp=%d\n",
                                 s_fpsmLogCount, presentCount, static_cast<int>(s.prim.type), c.frame.fbp, c.frame.fbw,
                                 c.frame.psm, c.frame.fbmsk, c.zbuf.zbp, c.zbuf.zmask ? 1 : 0,
                                 s.prim.tme ? 1 : 0, c.tex0.tbp0, c.tex0.tbw, c.tex0.psm, s.textureWidth, s.textureHeight,
                                 s.prim.abe ? 1 : 0, (unsigned long long)c.alpha, (unsigned long long)c.test, s.colclamp ? 1 : 0);
                }
            }
            return;
        }
        // a draw through a different-format view (CT16) of memory that a CT32/CT24 target already owns writes bit fields of its
        // pixels; it cannot be rasterised into the RGBA target at the same coordinates
        for (const RenderTarget &t : targets)
            if (t.fbp == s.context.frame.fbp && t.usedW != 0u && family16(t.psm) != family16(fpsm))
            {
                ++stats.skippedPsm;
                dumpSkipped(s, b, "view");
                if (statsEnabled)
                {
                    static uint32_t s_viewLogCount = 0u;
                    if (s_viewLogCount < 24u)
                    {
                        ++s_viewLogCount;
                        const GSContext &c = s.context;
                        const GSVertex &v0 = b.vertices[0], &v1 = b.vertices[b.vertices.size() > 1 ? 1 : 0];
                        std::fprintf(stderr,
                                     "[gs-hw-skip-psm] branch=view #%u pres=%d shufWhy=%d prim=%d fbp=%u fbw=%u rtPsm=0x%x fpsm=0x%x rtUsed=%ux%u fbmsk=0x%x zbp=0x%x zmsk=%d tme=%d tbp=0x%x tbw=%u tpsm=0x%x %ux%u abe=%d alpha=0x%llx test=0x%llx colclamp=%d v0=(%.1f,%.1f uv=%u,%u rgba=%u,%u,%u,%u) v1=(%.1f,%.1f uv=%u,%u)\n",
                                     s_viewLogCount, presentCount, shuffleWhy, static_cast<int>(s.prim.type),
                                     c.frame.fbp, c.frame.fbw, t.psm, c.frame.psm, t.usedW, t.usedH,
                                     c.frame.fbmsk, c.zbuf.zbp, c.zbuf.zmask ? 1 : 0,
                                     s.prim.tme ? 1 : 0, c.tex0.tbp0, c.tex0.tbw, c.tex0.psm, s.textureWidth, s.textureHeight,
                                     s.prim.abe ? 1 : 0, (unsigned long long)c.alpha, (unsigned long long)c.test, s.colclamp ? 1 : 0,
                                     v0.x, v0.y, v0.u, v0.v, (unsigned)v0.r, (unsigned)v0.g, (unsigned)v0.b, (unsigned)v0.a,
                                     v1.x, v1.y, v1.u, v1.v);
                    }
                }
                return;
            }
        if (havePending && !sameState(pendingState, s))
            flushPending();
        if (!havePending)
        {
            pendingState = s;
            havePending = true;
        }
        const float zmax = zMaxFor(s.context.zbuf.psm);
        const float texW = static_cast<float>(std::max<uint16_t>(s.textureWidth, 1)), texH = static_cast<float>(std::max<uint16_t>(s.textureHeight, 1));
        const auto texelUV = [&](const GSVertex &v, float &u, float &t)
        {
            if (s.prim.fst)
            {
                u = static_cast<float>(v.u) / 16.0f;
                t = static_cast<float>(v.v) / 16.0f;
            }
            else
            {
                u = 0.0f;
                t = 0.0f;
            }
        };
        const auto flatTexelUV = [&](const GSVertex &v, float &u, float &t)
        {
            if (s.prim.fst)
            {
                u = v.u / 16.0f;
                t = v.v / 16.0f;
            }
            else
            {
                const float q = std::fabs(v.q) < 1e-20f ? 1e-20f : v.q;
                u = v.s / q * texW;
                t = v.t / q * texH;
            }
        };
        const float dstScale = targetScaleFor(s.context.frame.fbw);
        if (line)
        {
            // a GS line covers about one pixel across its length: drawn as a quad one PS2 pixel wide around the segment
            // (at least one pixel long), colour/Z/texture coordinates taken from the nearer end point. The game uses
            // them for the sand streaks and for the per-frame black line that clears row 0 of the frame buffer.
            const GSVertex &a = b.vertices[0], &c = b.vertices[1];
            float dx = c.x - a.x, dy = c.y - a.y;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len < 1e-4f)
                dx = 1.0f, dy = 0.0f;
            else
                dx /= len, dy /= len;
            const float ext = len < 1.0f ? (1.0f - len) * 0.5f : 0.0f; // short lines still cover one pixel
            const float nx = -dy * 0.5f, ny = dx * 0.5f;
            GSVertex e[2] = {a, c};
            e[0].x -= dx * ext; e[0].y -= dy * ext;
            e[1].x += dx * ext; e[1].y += dy * ext;
            const int order[6][2] = {{0, 1}, {1, 1}, {0, -1}, {1, 1}, {1, -1}, {0, -1}};
            // across the line the quad is centred on the PS2 pixel centre (sample + 0.5), so it covers every host pixel of
            // the pixels it crosses; along the line it covers [start, end) like a sprite edge
            const float centre = 0.5f - 0.5f / dstScale;
            for (const auto &o : order)
            {
                GSVertex v = e[o[0]];
                v.x += nx * static_cast<float>(o[1]) + centre * std::fabs(dy);
                v.y += ny * static_cast<float>(o[1]) + centre * std::fabs(dx);
                float u, t;
                texelUV(v, u, t);
                addVertex(s, v, u, t, zmax, dstScale);
            }
        }
        else if (tri)
        {
            for (int i = 0; i < 3; ++i)
            {
                float u, t;
                texelUV(b.vertices[i], u, t);
                addVertex(s, b.vertices[i], u, t, zmax, dstScale);
            }
        }
        else if (point)
        {
            const GSVertex &a = b.vertices[0];
            float u0 = 0.0f, v0 = 0.0f;
            if (s.prim.tme)
                flatTexelUV(a, u0, v0);
            const float xs[2] = {a.x, a.x + 1.0f};
            const float ys[2] = {a.y, a.y + 1.0f};
            const int order[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
            for (const auto &o : order)
            {
                GSVertex v = a;
                v.x = xs[o[0]];
                v.y = ys[o[1]];
                addVertex(s, v, u0, v0, zmax, dstScale);
                pending.back().s = u0 / texW;
                pending.back().t = v0 / texH;
                pending.back().q = 1.0f;
                pending.back().cu0 = u0;
                pending.back().cv0 = v0;
                pending.back().cu1 = u0;
                pending.back().cv1 = v0;
            }
            ++stats.pointDraws;
        }
        else
        {
            const GSVertex &a = b.vertices[0];
            const GSVertex &c = b.vertices[1];
            float u0, v0, u1, v1;
            flatTexelUV(a, u0, v0);
            flatTexelUV(c, u1, v1);
            GSDrawState sp = s; // sprites carry texel UVs, never STQ
            (void)sp;
            GSVertex corner[4] = {a, a, a, a};
            const float xs[2] = {a.x, c.x};
            const float ys[2] = {a.y, c.y};
            const float us[2] = {u0, u1}, vs[2] = {v0, v1};
            // the texel coordinates of the first and last pixel the GS covers (pixel n is covered when lo <= n < hi);
            // a sprite covering no pixel on the GS keeps its whole range
            const auto sampled = [](float p0, float p1, float t0, float t1, float &lo, float &hi)
            {
                lo = std::min(t0, t1);
                hi = std::max(t0, t1);
                const float first = std::ceil(std::min(p0, p1)), last = std::ceil(std::max(p0, p1)) - 1.0f;
                if (last < first || p1 == p0)
                    return;
                const float ta = t0 + (first - p0) * (t1 - t0) / (p1 - p0), tb = t0 + (last - p0) * (t1 - t0) / (p1 - p0);
                lo = std::min(ta, tb);
                hi = std::max(ta, tb);
            };
            float cu0, cu1, cv0, cv1;
            sampled(xs[0] - s.context.xyoffset.ofx / 16.0f, xs[1] - s.context.xyoffset.ofx / 16.0f, u0, u1, cu0, cu1);
            sampled(a.y - s.context.xyoffset.ofy / 16.0f, c.y - s.context.xyoffset.ofy / 16.0f, v0, v1, cv0, cv1);
            // A picture drawn as strips (full-screen passes, logos, fonts) continues across each strip seam: there the clamp
            // would repeat the last sampled texel for the host pixels between the two strips' GS sample points (a step at
            // every seam). The side a sprite shares with the previous sprite of the batch, with the texture continuing
            // across it, is left open on both sprites; outer edges stay clamped.
            SpriteEdges cur{{xs[0], xs[1]}, {ys[0], ys[1]}, {us[0], us[1]}, {vs[0], vs[1]}};
            if (lastSprite.batch == batchSerial && lastSprite.end == pending.size() && lastSprite.end >= 6)
                openSharedSide(lastSprite.edges, cur, &pending[lastSprite.end - 6], cu0, cu1, cv0, cv1);
            const int order[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
            for (const auto &o : order)
            {
                GSVertex v = c; // colour, z, fog come from the second vertex
                v.x = xs[o[0]];
                v.y = ys[o[1]];
                addVertex(s, v, us[o[0]], vs[o[1]], zmax, dstScale);
                pending.back().s = us[o[0]] / texW;
                pending.back().t = vs[o[1]] / texH;
                pending.back().q = 1.0f;
                pending.back().cu0 = cu0;
                pending.back().cv0 = cv0;
                pending.back().cu1 = cu1;
                pending.back().cv1 = cv1;
            }
            lastSprite = {cur, pending.size(), batchSerial};
            (void)corner;
        }
        ++stats.draws;
    }

    void submitRun(const GSDrawState &s, const GSVertex *verts, const uint8_t *counts, uint32_t primCount)
    {
        const GSPrimType type = s.prim.type;
        const bool tri = (type == GS_PRIM_TRIANGLE || type == GS_PRIM_TRISTRIP || type == GS_PRIM_TRIFAN);
        const uint8_t fpsm = s.context.frame.psm;
        const bool validFpsm = (fpsm == GS_PSM_CT32 || fpsm == GS_PSM_CT24 || fpsm == GS_PSM_CT16 || fpsm == GS_PSM_CT16S);
        if (!tri || family16(fpsm) || !validFpsm)
        {
            GSPrimitiveBatch b{};
            b.state = s;
            uint32_t vIdx = 0u;
            for (uint32_t i = 0u; i < primCount; ++i)
            {
                const uint32_t vc = counts[i];
                b.vertexCount = static_cast<uint8_t>(vc);
                for (uint32_t k = 0u; k < vc; ++k)
                    b.vertices[k] = verts[vIdx + k];
                vIdx += vc;
                submit(b);
            }
            return;
        }

        flushShuffle();
        for (const RenderTarget &t : targets)
        {
            if (t.fbp == s.context.frame.fbp && t.usedW != 0u && family16(t.psm) != family16(fpsm))
            {
                GSPrimitiveBatch b{};
                b.state = s;
                const uint32_t vc = std::min<uint32_t>(counts[0], 3u);
                b.vertexCount = static_cast<uint8_t>(vc);
                for (uint32_t k = 0u; k < vc; ++k)
                    b.vertices[k] = verts[k];
                submit(b);
                stats.skippedPsm += (primCount > 1u) ? (primCount - 1u) : 0u;
                return;
            }
        }

        if (havePending && !sameState(pendingState, s))
            flushPending();
        if (!havePending)
        {
            pendingState = s;
            havePending = true;
        }

        const GSContext &c = s.context;
        const float zmax = zMaxFor(c.zbuf.psm);
        const float dstScale = targetScaleFor(c.frame.fbw);
        const bool fst = s.prim.fst;
        const float half = 0.5f / dstScale;
        const float offX = half - static_cast<float>(c.xyoffset.ofx) * (1.0f / 16.0f);
        const float offY = half - static_cast<float>(c.xyoffset.ofy) * (1.0f / 16.0f);
        const double invZMax = 1.0 / static_cast<double>(zmax);
        const bool hasZMask = (zmax < 4294967295.0f);
        const bool fixZ = hasZMask && basara::settings::fixZFighting();
        const double wrapMod = (zmax < 70000.0f) ? 65536.0 : 16777216.0;
        const uint64_t zMask = (zmax < 70000.0f) ? 0xFFFFull : 0xFFFFFFull;

        auto pushFastVertex = [&](const GSVertex &v, float u, float tv)
        {
            if (pending.empty())
                firstRawZ = v.z;
            HwVertex &h = pending.emplace_back();
            h.x = v.x + offX;
            h.y = v.y + offY;
            double zq = (v.z > 0.0) ? v.z : 0.0;
            if (hasZMask)
            {
                if (fixZ)
                {
                    if (zq >= wrapMod)
                        zq = std::fmod(zq, wrapMod);
                }
                else
                {
                    zq = static_cast<double>(static_cast<uint64_t>(zq) & zMask);
                }
            }
            const double zn = zq * invZMax;
            h.z = static_cast<float>((zn < 1.0) ? zn : 1.0);
            h.r = v.r;
            h.g = v.g;
            h.b = v.b;
            h.a = v.a;
            h.s = v.s;
            h.t = v.t;
            h.q = v.q;
            h.u = u;
            h.v = tv;
        };

        pending.reserve(pending.size() + static_cast<size_t>(primCount) * 3u);

        uint32_t vIdx = 0u;
        for (uint32_t i = 0u; i < primCount; ++i)
        {
            const uint32_t vc = counts[i];
            if (vc != 3u)
            {
                GSPrimitiveBatch b{};
                b.state = s;
                b.vertexCount = static_cast<uint8_t>(vc);
                for (uint32_t k = 0u; k < vc; ++k)
                    b.vertices[k] = verts[vIdx + k];
                vIdx += vc;
                submit(b);
                if (!havePending)
                {
                    pendingState = s;
                    havePending = true;
                }
                continue;
            }

            const GSVertex &v0 = verts[vIdx];
            const GSVertex &v1 = verts[vIdx + 1u];
            const GSVertex &v2 = verts[vIdx + 2u];
            if (std::fabs(v0.x - v1.x) < 0.05f && std::fabs(v0.y - v1.y) < 0.05f &&
                std::fabs(v0.x - v2.x) < 0.05f && std::fabs(v0.y - v2.y) < 0.05f)
            {
                GSPrimitiveBatch b{};
                b.state = s;
                b.vertexCount = 3u;
                b.vertices[0] = v0;
                b.vertices[1] = v1;
                b.vertices[2] = v2;
                vIdx += 3u;
                submit(b);
                if (!havePending)
                {
                    pendingState = s;
                    havePending = true;
                }
                continue;
            }

            if (fst)
            {
                pushFastVertex(v0, static_cast<float>(v0.u) * (1.0f / 16.0f), static_cast<float>(v0.v) * (1.0f / 16.0f));
                pushFastVertex(v1, static_cast<float>(v1.u) * (1.0f / 16.0f), static_cast<float>(v1.v) * (1.0f / 16.0f));
                pushFastVertex(v2, static_cast<float>(v2.u) * (1.0f / 16.0f), static_cast<float>(v2.v) * (1.0f / 16.0f));
            }
            else
            {
                pushFastVertex(v0, 0.0f, 0.0f);
                pushFastVertex(v1, 0.0f, 0.0f);
                pushFastVertex(v2, 0.0f, 0.0f);
            }
            vIdx += 3u;
            ++stats.draws;
        }
    }

    void flushPending()
    {
        GsOpScope opScope("flushPending");
        ++batchSerial; // the next sprite starts a new batch: no seam with the previous one
        flushShuffle();
        if (!havePending || pending.empty())
        {
            havePending = false;
            pending.clear();
            return;
        }
        havePending = false;
        if (!ensure())
        {
            pending.clear();
            return;
        }
        draw(pendingState, pending);
        pending.clear();
    }

    void blendState(const GSDrawState &s, bool &enabled, GLenum &sf, GLenum &df, float &fixScale, float &constant, GLenum &equation, bool &soft, int &hwBlendMode, bool &twoPassInvSub)
    {
        enabled = false;
        soft = false;
        hwBlendMode = 0;
        twoPassInvSub = false;
        equation = kFuncAdd;
        sf = kOne; df = kZero;
        fixScale = 1.0f / 128.0f;
        constant = 0.0f;
        if (!s.prim.abe)
            return;
        const uint64_t alpha = s.context.alpha;
        const uint32_t a = alpha & 3, b = (alpha >> 2) & 3, c = (alpha >> 4) & 3, d = (alpha >> 6) & 3;
        const uint32_t fix = static_cast<uint32_t>((alpha >> 32) & 0xFF);
        GLenum cs, cd; // factor C and 1-C
        if (c == 0) { cs = kSrc1Alpha; cd = kOneMinusSrc1Alpha; }
        else if (c == 2 && fix <= 128u) { cs = kConstantColor; cd = kOneMinusConstantColor; constant = fix / 128.0f; }
        else { soft = true; cs = kSrc1Alpha; cd = kOneMinusSrc1Alpha; } // C = Ad or FIX > 0x80
        // COLCLAMP=0: results wrap around instead of saturating, below 0 (B != 0) and above 255 (Cs*C + Cd). The character
        // shadow-volume pass counts in the G channel this way (Cs*FIX + Cd, G cleared to 127): it draws its triangles once
        // adding 255 (= -1) and once adding 1. Clamping saturated the first half at 255, the second could not undo it, and
        // everything the volume covered was darkened (black wedges on walls, rectangles under Kratos).
        if ((s.colclamp & 1u) == 0u && a != b)
            soft = true;
        if (a == b)
        {
            // (A-A)*C + D = D (D=0 -> Cs, D=1 -> Cd, D=2/3 -> 0)
            if (d == 0) return;
            enabled = true; sf = kZero; df = (d == 1u) ? kOne : kZero;
            if (s.pabe)
                soft = true;
            return;
        }
        enabled = true;
        const bool colClamp = (s.colclamp & 1u) != 0u;
        if (a == 0 && b == 1 && d == 1) { sf = cs; df = cd; }            // Cs*C + Cd*(1-C)
        else if (a == 1 && b == 0 && d == 0) { sf = cd; df = cs; }       // Cd*C + Cs*(1-C)
        else if (a == 0 && b == 2 && d == 1)
        {
            if (colClamp && !s.pabe && c == 2u && fix > 128u)
            { soft = false; hwBlendMode = 5; sf = kOne; df = kOne; } // clamp(Cs*FIX/128) + Cd
            else { sf = cs; df = kOne; } // Cs*C + Cd
        }
        else if (a == 1 && b == 2 && d == 0) { sf = kOne; df = cs; }     // Cs + Cd*C
        else if (a == 2 && b == 1 && d == 1) { sf = kZero; df = cd; }    // Cd*(1-C)
        else if (a == 1 && b == 2 && d == 2)
        {
            if (colClamp && !s.pabe && c == 2u && fix > 128u)
            { soft = false; hwBlendMode = 4; sf = kDstColor; df = kOne; } // Cd*(FIX-128)/128 + Cd
            else { sf = kZero; df = cs; } // Cd*C
        }
        else if (a == 0 && b == 2 && d == 2)
        {
            if (colClamp && !s.pabe && c == 2u && fix > 128u)
            { soft = false; hwBlendMode = 5; sf = kOne; df = kZero; } // clamp(Cs*FIX/128)
            else { sf = cs; df = kZero; } // Cs*C
        }
        else if (a == 2 && b == 0 && d == 2) { sf = kZero; df = kZero; } // 0
        else if (a == 2 && b == 0 && d == 1)
        {
            if (colClamp && !s.pabe && c == 2u && fix > 128u)
            { soft = false; hwBlendMode = 5; sf = kOne; df = kOne; equation = kFuncReverseSubtract; } // Cd - clamp(Cs*FIX/128)
            else { sf = cs; df = kOne; equation = kFuncReverseSubtract; } // Cd - Cs*C
        }
        else if (a == 2 && b == 1 && d == 0) { sf = kOne; df = cs; equation = kFuncSubtract; }       // Cs - Cd*C
        else if (a == 1 && b == 0 && d == 2) { sf = cs; df = cs; equation = kFuncReverseSubtract; }   // (Cd - Cs)*C
        else if (a == 0 && b == 1 && d == 2) { sf = cs; df = cs; equation = kFuncSubtract; }          // (Cs - Cd)*C
        else if (colClamp && !s.pabe && a == 1u && b == 2u && d == 1u && (c == 0u || (c == 2u && fix <= 128u)))
        {
            // Cd * (1 + C): oColor holds min(C, 1), fixed-function computes Cd * oColor + Cd.
            soft = false;
            hwBlendMode = (c == 0u) ? 2 : 3;
            sf = kDstColor;
            df = kOne;
        }
        else if (colClamp && !s.pabe && a == 0u && b == 2u && d == 0u && (c == 0u || c == 2u))
        {
            // Cs * (1 + C): computed directly in shader into oColor.
            soft = false;
            hwBlendMode = (c == 0u) ? 6 : 7;
            sf = kOne;
            df = kZero;
        }
        else if (colClamp && !s.pabe && a == 1u && b == 0u && c == 0u && d == 1u &&
                 s.context.zbuf.zmask != 0u &&
                 (((s.context.test & 1u) == 0u) || (((s.context.test >> 12) & 3u) == 0u)))
        {
            // (Cd - Cs)*(As/128) + Cd -> Pass 1: Cd*(1 + As/128) via hwBlendMode=2; Pass 2: - Cs*(As/128).
            soft = false;
            hwBlendMode = 2;
            sf = kDstColor;
            df = kOne;
            twoPassInvSub = true;
        }
        else { soft = true; sf = cs; df = cd; }
        if (s.pabe)
            soft = true;
        // uSwBlend in the fragment shader handles all A,B,D in 0..3, C in 0..2 (As/Ad/FIX), COLCLAMP=0, and PABE.
        // Only C=3 is a hardware-reserved ALPHA selector not directly represented.
        if (c == 3u)
            ++stats.unsupportedBlend;
    }

    int dumpPresents = std::getenv("GOW_GS_HW_DUMP") ? std::atoi(std::getenv("GOW_GS_HW_DUMP")) : -1;
    int presentCount = 0, dumped = 0, dumpedAt = 0;
    const int dumpMax = std::getenv("GOW_GS_HW_DUMPMAX") ? std::atoi(std::getenv("GOW_GS_HW_DUMPMAX")) : 4000;
    bool dumpAfterSkip = false;
    const bool dumpAll = std::getenv("GOW_GS_HW_DUMPALL") != nullptr;

    int onlyLo = std::getenv("GOW_GS_HW_ONLY") ? std::atoi(std::getenv("GOW_GS_HW_ONLY")) : -1;
    int onlyHi = std::getenv("GOW_GS_HW_ONLY") && std::strchr(std::getenv("GOW_GS_HW_ONLY"), '-') ? std::atoi(std::strchr(std::getenv("GOW_GS_HW_ONLY"), '-') + 1) : 1 << 30;
    int frameBatch = 0;

    // Z buffers whose memory the game has inverted (Z' = 0xFFFFFF - Z) with a full-screen colour draw into the Z memory
    // (CT24 at FBP == ZBP, Cs - Cd with Cs = 255): the shadow passes invert the Z buffer, draw the shadow mask with ZTST GEQUAL
    // (= LEQUAL against the real depth) and invert it back. The GL depth buffer keeps the real depth; while the flag is set,
    // depth tests use 1 - z and the reversed comparison, which is the same test on the inverted memory.
    std::vector<uint32_t> invertedZ;
    bool zInverted(uint32_t zbp) const { return std::find(invertedZ.begin(), invertedZ.end(), zbp) != invertedZ.end(); }
    static bool isZInversion(const GSDrawState &s, const std::vector<HwVertex> &verts)
    {
        const GSContext &c = s.context;
        const uint64_t al = c.alpha;
        if (c.frame.fbp != c.zbuf.zbp || c.frame.psm != GS_PSM_CT24 || s.prim.tme || !s.prim.abe || c.frame.fbmsk != 0u ||
            (al & 0xFFu) != 0xA4u || ((al >> 32) & 0xFFu) != 0x80u || verts.empty())
            return false;
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (const HwVertex &v : verts)
        {
            if (v.r < 254.5f || v.g < 254.5f || v.b < 254.5f)
                return false;
            x0 = std::min(x0, v.x), y0 = std::min(y0, v.y), x1 = std::max(x1, v.x), y1 = std::max(y1, v.y);
        }
        return x0 <= c.scissor.x0 + 1.0f && y0 <= c.scissor.y0 + 1.0f && x1 >= c.scissor.x1 && y1 >= c.scissor.y1;
    }

    void draw(const GSDrawState &s, const std::vector<HwVertex> &verts)
    {
        GsProfScope drawProf(g_profGsDrawUs);
        const Api &g = gl();
        ++frameBatch;
        if (onlyLo >= 0 && (frameBatch < onlyLo || frameBatch > onlyHi) && s.context.frame.fbp == 0 && s.context.frame.fbw == 8 && !(s.prim.tme && s.context.tex0.tbp0 == 0))
            return;
        const GSContext &c = s.context;
        // GOW_GS_HW_SKIPTBP=<hex>: debug, skip draws textured from that block (bisecting post passes)
        static const long skipTbp = std::getenv("GOW_GS_HW_SKIPTBP") ? std::strtol(std::getenv("GOW_GS_HW_SKIPTBP"), nullptr, 16) : -1;
        if (skipTbp >= 0 && s.prim.tme && static_cast<long>(c.tex0.tbp0) == skipTbp)
            return;
        static const double dumpAtSec = std::getenv("GOW_GS_HW_DUMPAT") ? std::atof(std::getenv("GOW_GS_HW_DUMPAT")) : -1.0;
        static const auto t0 = std::chrono::steady_clock::now();
        if (dumpAtSec >= 0.0 && dumpedAt == 0 && frameBatch == 1)
        {
            const double nowSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (nowSec >= dumpAtSec)
                dumpedAt = 1;
        }
        if (dumpedAt == 1 && dumped < dumpMax && dumpPresents < 0)
            dumpPresents = 0, presentCount = 0;
        if (dumpPresents >= 0 && presentCount >= dumpPresents && presentCount < dumpPresents + 3 && dumped < dumpMax && (dumpAll || c.frame.fbp == 208 || c.frame.fbp == 320 || dumped < 40 || dumpAfterSkip))
        {
            ++dumped;
            const HwVertex &v0 = verts[0];
            float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f, cmax = 0.0f, amax = 0.0f, zlo = 2.0f, zhi = -1.0f;
            for (const HwVertex &v : verts)
            {
                bx0 = std::min(bx0, v.x), by0 = std::min(by0, v.y), bx1 = std::max(bx1, v.x), by1 = std::max(by1, v.y);
                cmax = std::max({cmax, v.r, v.g, v.b}), amax = std::max(amax, v.a), zlo = std::min(zlo, v.z), zhi = std::max(zhi, v.z);
            }
            const float zscale = zMaxFor(c.zbuf.psm) < 4294967295.0f ? zMaxFor(c.zbuf.psm) : 16777215.0f;
            std::fprintf(stderr, "[gs-hw-dump-bb] #%d %.0f-%.0f,%.0f-%.0f ta0=%x ta1=%x aem=%d fge=%d tfx=%u tcc=%u iip=%d cmax=%.0f amax=%.0f prim=%u z=%x-%x\n",
                         dumped, bx0, bx1, by0, by1, s.texa.ta0, s.texa.ta1, s.texa.aem ? 1 : 0, s.prim.fge ? 1 : 0,
                         c.tex0.tfx, c.tex0.tcc, s.prim.iip ? 1 : 0, cmax, amax, static_cast<unsigned>(s.prim.type),
                         static_cast<unsigned>(zlo * zscale + 0.5f), static_cast<unsigned>(zhi * zscale + 0.5f));
            std::fprintf(stderr,
                         "[gs-hw-dump] #%d fb=%d verts=%zu fbp=%u fbw=%u fpsm=%u zbp=%x zpsm=%x zmsk=%d tme=%d tbp=%x tbw=%u tpsm=%u %ux%u cbp=%x test=%llx alpha=%llx abe=%d fbmsk=%x rawz=%.0f v0=(%.1f,%.1f z=%.3f col=%.0f,%.0f,%.0f,%.0f uv=%.1f,%.1f) scis=%u-%u,%u-%u\n",
                         dumped, frameBatch, verts.size(), c.frame.fbp, c.frame.fbw, c.frame.psm, c.zbuf.zbp, c.zbuf.psm, c.zbuf.zmask ? 1 : 0, s.prim.tme ? 1 : 0,
                         c.tex0.tbp0, c.tex0.tbw, c.tex0.psm, s.textureWidth, s.textureHeight, c.tex0.cbp, (unsigned long long)c.test,
                         (unsigned long long)c.alpha, s.prim.abe ? 1 : 0, c.frame.fbmsk, firstRawZ, v0.x, v0.y, v0.z, v0.r, v0.g, v0.b, v0.a, v0.u, v0.v,
                         c.scissor.x0, c.scissor.x1, c.scissor.y0, c.scissor.y1);
        }
        RenderTarget &rt = target(c.frame.fbp, c.frame.fbw);
        const uint32_t drawFbw = std::max<uint32_t>(c.frame.fbw, 1u);
        if (rt.activeFbw != drawFbw)
        {
            rt.activeFbw = drawFbw;
            rt.usedW = 0u;
            rt.usedH = 0u;
            std::memset(rt.rowDrawSeq, 0, sizeof(rt.rowDrawSeq));
            std::memset(rt.pageDrawSeq, 0, sizeof(rt.pageDrawSeq));
        }
        const uint32_t earlyZtst = ((c.test >> 16) & 1u) ? static_cast<uint32_t>((c.test >> 17) & 3u) : 1u;
        const bool earlyIs2dSprite = (s.prim.type == GS_PRIM_SPRITE) || s.prim.fst;
        bool earlyNearUiHud = false;
        {
            RenderTarget *earlySrc = nullptr;
            bool earlyHasZSrc = false;
            bool earlyIsRtSample = false;
            if (s.prim.tme)
            {
                const auto family = [](uint8_t psm) { return (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S) ? 16 : (psm == GS_PSM_CT32 || psm == GS_PSM_CT24) ? 32 : 0; };
                if (family(c.tex0.psm) != 0 && (c.tex0.tbp0 % 32u) == 0u)
                    if (RenderTarget *candidate = findTarget(c.tex0.tbp0 / 32u))
                        if (family(candidate->psm) == family(c.tex0.psm) && !uploadedSinceDraw(*candidate, c.tex0.tbp0) &&
                            !overwrittenByDepth(*candidate))
                            earlySrc = candidate;
                const bool zFormat = c.tex0.psm == 0x30 || c.tex0.psm == 0x31 || c.tex0.psm == 0x32 || c.tex0.psm == 0x3A;
                if (zFormat && (c.tex0.tbp0 % 32u) == 0u)
                    for (const RenderTarget &t : targets)
                        if (t.depth && t.zbp == c.tex0.tbp0 / 32u && t.fbp != t.zbp)
                            { earlyHasZSrc = true; break; }
                if (earlyHasZSrc)
                    earlySrc = nullptr;
                earlyIsRtSample = (earlySrc != nullptr || earlyHasZSrc || findReinterpretSource(c.tex0.tbp0, c.tex0.psm) != nullptr);
            }
            const bool needEarlyNearUi = (basara::settings::ssao() > 0) || anyHdrOrLevelAFxEnabled() ||
                                         (basara::settings::anisotropy() > 1) || (basara::settings::spriteUpscale() > 0);
            if (needEarlyNearUi && rt.fbw >= 8u && !earlyIsRtSample && c.zbuf.zmask && s.prim.tme && !verts.empty())
            {
                float zLo = 2.0f, zHi = -1.0f;
                for (const HwVertex &v : verts)
                {
                    zLo = std::min(zLo, v.z);
                    zHi = std::max(zHi, v.z);
                }
                earlyNearUiHud = ((zHi - zLo) <= 1e-5f) && (zLo >= 0.999f || earlyZtst == 1u);
            }
            if (basara::settings::ssao() > 0)
            {
                if (earlySrc != nullptr && earlySrc != &rt && earlySrc->has3dDepth && !earlySrc->ssaoApplied)
                    applySsaoIfNeeded(*earlySrc);
                else if (rt.has3dDepth && !rt.ssaoApplied && ((earlyIsRtSample && earlySrc != &rt && c.zbuf.zmask) || earlyNearUiHud))
                    applySsaoIfNeeded(rt);
            }
            if (anyHdrOrLevelAFxEnabled())
            {
                if (rt.has3dDepth && !rt.hdrBloomApplied && earlyNearUiHud)
                    applyHdrPostIfNeeded(rt);
            }
        }
        const float dstScale = rt.targetScale;
        attachDepth(rt, c.zbuf.zbp);
        rt.psm = c.frame.psm;
        rt.lastOfyMod16 = static_cast<uint8_t>(c.xyoffset.ofy & 0xFu);
        bindFbo(rt.fbo);
        bindVao(vao);
        setViewport(rt.glW, rt.glH);
        setScissorTest(true);
        const int sx0 = c.scissor.x0, sy0 = c.scissor.y0;
        const int sw = std::max(0, static_cast<int>(c.scissor.x1) - sx0 + 1), sh = std::max(0, static_cast<int>(c.scissor.y1) - sy0 + 1);
        setScissorRect(static_cast<GLint>(std::floor(sx0 * dstScale)), static_cast<GLint>(std::floor(sy0 * dstScale)),
                       static_cast<GLsizei>(std::ceil(sw * dstScale)), static_cast<GLsizei>(std::ceil(sh * dstScale)));

        // depth
        // ZTE = 0 means no depth test on the GS (the movie player draws its picture sprite with TEST = 0): ALWAYS
        const uint32_t ztst = ((c.test >> 16) & 1u) ? static_cast<uint32_t>((c.test >> 17) & 3u) : 1u;
        static const bool noDepth = std::getenv("GOW_GS_HW_NODEPTH") != nullptr;
        // Z buffer in this target's own colour memory: tested and written in the shader against the colour words
        const bool zAlias = c.zbuf.zbp == c.frame.fbp && ((c.test >> 16) & 1u) != 0u &&
                            (c.frame.psm == GS_PSM_CT32 || c.frame.psm == GS_PSM_CT24);
        setDepthTest(!(noDepth || zAlias));
        const bool zInv = !zAlias && ((c.test >> 16) & 1u) != 0u && zInverted(c.zbuf.zbp);
        if (zInv)
            setDepthFunc(ztst == 0 ? kNever : ztst == 1 ? kAlways : ztst == 2 ? kLEqual : kLess);
        else
            setDepthFunc(ztst == 0 ? kNever : ztst == 1 ? kAlways : ztst == 2 ? kGEqual : kGreater);
        if (zInv)
        {
            flippedZBuf = verts;
            for (HwVertex &v : flippedZBuf)
                v.z = 1.0f - v.z;
        }
        bool useScratchVerts = zInv;
        if (isZInversion(s, verts))
        {
            if (zInverted(c.zbuf.zbp))
                invertedZ.erase(std::find(invertedZ.begin(), invertedZ.end(), c.zbuf.zbp));
            else
                invertedZ.push_back(c.zbuf.zbp);
        }
        const bool zwrite = !c.zbuf.zmask && !zAlias;
        const bool zAliasWrite = zAlias && !c.zbuf.zmask;
        const bool applyZBias = basara::settings::fixZFighting() && !earlyIs2dSprite && !zAlias &&
                                s.prim.type != GS_PRIM_SPRITE && ztst >= 2u && c.zbuf.zmask != 0;
        if (applyZBias)
            setPolygonOffsetFill(true, zInv ? -0.35f : 0.35f, zInv ? -1.5f : 1.5f);
        else
            setPolygonOffsetFill(false);

        // colour mask
        const uint32_t fbmsk = c.frame.fbmsk;
        const GLboolean mr = (fbmsk & 0xFF) == 0xFF ? kFalse : kTrue, mg = (fbmsk & 0xFF00) == 0xFF00 ? kFalse : kTrue,
                        mb = (fbmsk & 0xFF0000) == 0xFF0000 ? kFalse : kTrue, ma = (fbmsk & 0xFF000000u) == 0xFF000000u ? kFalse : kTrue;

        bool blend = false, softBlend = false, twoPassInvSub = false;
        int hwBlendMode = 0;
        GLenum sf, df, equation;
        float fixScale, constant;
        blendState(s, blend, sf, df, fixScale, constant, equation, softBlend, hwBlendMode, twoPassInvSub);
        // COLCLAMP=0 with Cs*FIX + Cd and one flat untextured colour (the shadow-volume counting passes: G += 255, then
        // G += 1, modulo 256): every fragment adds the same constant modulo 256, and additions commute, so the fixed-function
        // blend does it in one draw: adding v < 128 is an add, adding v >= 128 is subtracting 256 - v. Exact while the
        // count stays inside 0..255 (it starts at 127). Drawing such passes per triangle through the shader blend stalled
        // the renderer for seconds in fights with many shadow casters.
        float wrapAmount[3] = {0.0f, 0.0f, 0.0f};
        bool wrapCount = false;
        if (!s.pabe && softBlend && !zAliasWrite && (s.colclamp & 1u) == 0u && !s.prim.tme && !verts.empty())
        {
            const uint64_t al = c.alpha;
            const uint32_t a = al & 3u, b = (al >> 2) & 3u, cc = (al >> 4) & 3u, d = (al >> 6) & 3u, fix = static_cast<uint32_t>((al >> 32) & 0xFFu);
            if (a == 0u && b == 2u && cc == 2u && d == 1u)
            {
                const float col[3] = {verts[0].r, verts[0].g, verts[0].b};
                const GLboolean written[3] = {mr, mg, mb};
                bool flat = true;
                for (const HwVertex &v : verts)
                    flat = flat && v.r == col[0] && v.g == col[1] && v.b == col[2];
                int direction = 0; // +1 add, -1 subtract, 2 mixed
                for (int ch = 0; ch < 3 && flat; ++ch)
                {
                    if (!written[ch])
                        continue;
                    const uint32_t v = std::min<uint32_t>(255u, (static_cast<uint32_t>(col[ch]) * fix) >> 7);
                    const int dir = v >= 128u ? -1 : 1;
                    direction = direction == 0 || direction == dir ? dir : 2;
                    // the blend multiplies the constant by the source colour (Cs / 255): factor = amount / source
                    wrapAmount[ch] = col[ch] > 0.0f ? static_cast<float>(dir < 0 ? 256u - v : v) / col[ch] : 0.0f;
                }
                if (flat && (direction == 1 || direction == -1))
                {
                    wrapCount = true;
                    softBlend = false;
                    blend = true;
                    sf = kConstantColor;
                    df = kOne;
                    equation = direction < 0 ? kFuncReverseSubtract : kFuncAdd;
                }
            }
        }
        if (softBlend || zAliasWrite) // the shader produces the final colour (a Z write replaces the colour word)
            blend = false;
        if (blend)
        {
            setBlendFuncEq(equation, kFuncAdd, sf, df, kOne, kZero);
            if (wrapCount)
                g.BlendColor(wrapAmount[0], wrapAmount[1], wrapAmount[2], 0.0f);
            else
                g.BlendColor(constant, constant, constant, constant);
        }
        else
            setBlendOff();

        const uint64_t al = c.alpha;
        const bool date = ((c.test >> 14) & 1u) != 0u && c.frame.psm != GS_PSM_CT24;
        const bool pabeActive = s.prim.abe && s.pabe && !zAliasWrite && softBlend;
        const bool fbaActive = (c.fba & 1u) != 0u && c.frame.psm != GS_PSM_CT24;
        if (date || softBlend || zAlias)
        {
            bindTex2D(4u, rt.color);
            g.TextureBarrier();
            ++stats.barriers;
        }
        if (softBlend)
        {
            ++stats.softBlendBatches;
            if (statsEnabled && stats.softBlendBatches <= 12)
            {
                std::fprintf(stderr, "[gs-hw-softblend] #%llu a=%u b=%u c=%u d=%u fix=%u colclamp=%u pabe=%d tme=%d\n",
                             (unsigned long long)stats.softBlendBatches,
                             (unsigned)(al & 3u), (unsigned)((al >> 2) & 3u),
                             (unsigned)((al >> 4) & 3u), (unsigned)((al >> 6) & 3u),
                             (unsigned)((al >> 32) & 0xFFu), (unsigned)(s.colclamp & 1u),
                             s.pabe ? 1 : 0, s.prim.tme ? 1 : 0);
            }
        }
        bool isRtSample = false;
        RenderTarget *src = nullptr, *zsrc = nullptr, *rsrc = nullptr;
        bool effectiveIndexed = false, wantSpriteXbr = false;
        int wantAniso = 0;
        uint32_t resolvedTexW = 1u, resolvedTexH = 1u;
        float halfBloomOff = 0.0f;
        if (s.prim.tme)
        {
            // a texture that lives in a render target of the same format is sampled straight from it
            const auto family = [](uint8_t psm) { return (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S) ? 16 : (psm == GS_PSM_CT32 || psm == GS_PSM_CT24) ? 32 : 0; };
            if (family(c.tex0.psm) != 0 && (c.tex0.tbp0 % 32u) == 0u)
                if (RenderTarget *candidate = findTarget(c.tex0.tbp0 / 32u))
                    if (family(candidate->psm) == family(c.tex0.psm) && !uploadedSinceDraw(*candidate, c.tex0.tbp0) &&
                        !overwrittenByDepth(*candidate))
                        src = candidate;
            if (src == &rt)
                g.TextureBarrier();
            Texture dummy;
            const bool zFormat = c.tex0.psm == 0x30 || c.tex0.psm == 0x31 || c.tex0.psm == 0x32 || c.tex0.psm == 0x3A;
            if (zFormat && (c.tex0.tbp0 % 32u) == 0u)
                for (RenderTarget &t : targets)
                    if (t.depth && t.zbp == c.tex0.tbp0 / 32u && t.fbp != t.zbp)
                        zsrc = &t;
            if (zsrc)
                src = nullptr;
            if (!src && !zsrc)
                rsrc = findReinterpretSource(c.tex0.tbp0, c.tex0.psm);
            if (rsrc == &rt)
                g.TextureBarrier();
            isRtSample = (src != nullptr || rsrc != nullptr || zsrc != nullptr);
            const bool indexed = !(src || rsrc || zsrc) && isIndexed(c.tex0.psm) && vram != nullptr;
            effectiveIndexed = indexed;
            if (!stateCacheOn || activeTexUnit != 0u)
            {
                activeTexUnit = 0u;
                g.ActiveTexture(kTexture0);
            }
            const uint64_t decBefore = stats.texDecodes;
            Texture &tex = (src || rsrc || zsrc) ? dummy : indexed ? indexTextureFor(s) : textureFor(s);
            if (stats.texDecodes != decBefore)
            {
                boundTex2D[0] = ~0u;
                if (tex.id < texParamById.size())
                    texParamById[tex.id] = {};
            }
            resolvedTexW = tex.width;
            resolvedTexH = tex.height;
            const PaletteEntry *palEntry = indexed ? &paletteFor(s) : nullptr;
            GLuint replacementTexId = 0u;
            const bool replAllowed = basara::settings::loadReplacementTextures() || basara::settings::modsEnabled();
            if (!(src || rsrc || zsrc) && tex.pixelHashed &&
                (basara::settings::dumpTextures() ||
                 (replAllowed && replacements.hasReplacementFiles())))
            {
                const uint32_t replMetaBits =
                    static_cast<uint32_t>(c.tex0.psm & 0x3Fu) |
                    (static_cast<uint32_t>(c.tex0.tw & 0xFu) << 6u) |
                    (static_cast<uint32_t>(c.tex0.th & 0xFu) << 10u) |
                    (static_cast<uint32_t>(s.texa.ta0 & 0xFFu) << 15u) |
                    ((s.texa.aem ? 1u : 0u) << 23u) |
                    (static_cast<uint32_t>(s.texa.ta1 & 0xFFu) << 24u);

                if (indexed && basara::settings::dumpTextures() && palEntry != nullptr)
                {
                    const ps2x::tex_repl::TexReplKey dKey{tex.pixelHash, palEntry->rgbaHash, replMetaBits};
                    if (!replacements.isDumped(dKey))
                    {
                        std::vector<uint8_t> idxCopy(static_cast<size_t>(tex.width) * tex.height);
                        for (uint32_t y = 0; y < tex.height; ++y)
                            GSMem::ReadIndexRun(vram, c.tex0.psm, c.tex0.tbp0, c.tex0.tbw, 0u, y, tex.width,
                                                idxCopy.data() + static_cast<size_t>(y) * tex.width);
                        replacements.queueDumpIndexed(tex.pixelHash, palEntry->rgbaHash, replMetaBits,
                                                     tex.width, tex.height, std::move(idxCopy), palEntry->colors);
                    }
                }
                if ((basara::settings::loadReplacementTextures() || basara::settings::modsEnabled()) && replacements.hasReplacementFiles())
                {
                    const ps2x::tex_repl::TexReplKey qKey{tex.pixelHash,
                                                          (indexed && palEntry) ? palEntry->rgbaHash : 0u,
                                                          replMetaBits};
                    replacementTexId = resolveReplacementGlTex(qKey);
                    if (replacementTexId != 0u)
                        effectiveIndexed = false;
                }
            }
            const bool is2dSprite = earlyIs2dSprite;
            const bool wantMip3d = basara::settings::mipmaps3d() && !src && !rsrc && !zsrc && !is2dSprite && s.linearFilter && g.GenerateMipmap != nullptr;
            wantAniso = (s.linearFilter && !is2dSprite && !earlyNearUiHud) ? basara::settings::anisotropy() : 0;
            const bool isStandardUiBlend = !s.prim.abe ||
                                           (((c.alpha & 3u) == 0u) && (((c.alpha >> 2) & 3u) == 1u) && (((c.alpha >> 6) & 3u) == 1u));
            wantSpriteXbr = (basara::settings::spriteUpscale() > 0) && !src && !rsrc && !zsrc &&
                            (replacementTexId == 0u) && is2dSprite && earlyNearUiHud &&
                            isStandardUiBlend && !softBlend && hwBlendMode == 0 &&
                            (dstScale > 1.01f) &&
                            tex.width >= 16u && tex.height >= 16u && tex.width <= 512u && tex.height <= 512u;
            const bool needDecodedMips = !is2dSprite && (wantMip3d || (wantAniso > 1 && g.TexParameterf && maxHwAniso > 1.0f)) && g.GenerateMipmap != nullptr;
            const bool wantRgbaDecode = !src && !rsrc && !zsrc && effectiveIndexed &&
                                        replacementTexId == 0u && !wantSpriteXbr &&
                                        tex.pixelHashed && palEntry != nullptr &&
                                        tex.width >= 8u && tex.height >= 8u &&
                                        (s.linearFilter || wantMip3d);
            GLuint decoded3dMipId = 0u;
            if (wantRgbaDecode)
            {
                const bool cutoutAlpha = ((c.test & 1u) != 0u) && (c.tex0.tcc != 0u);
                decoded3dMipId = resolveDecoded3dMipTex(s, tex, palEntry->colors.data(), palEntry->rgbaHash, cutoutAlpha, needDecodedMips);
                if (decoded3dMipId != 0u)
                    effectiveIndexed = false;
            }
            if (effectiveIndexed)
            {
                if (!stateCacheOn || activeTexUnit != 5u)
                {
                    activeTexUnit = 5u;
                    g.ActiveTexture(kTexture0 + 5);
                }
                bindTex2D(5u, palEntry->id);
            }
            const GLuint unit0Tex = zsrc ? zsrc->depth : src ? src->color : rsrc ? rsrc->color : (replacementTexId ? replacementTexId : (decoded3dMipId ? decoded3dMipId : tex.id));
            bindTex2D(0u, unit0Tex);
            const GLint filter = (effectiveIndexed || zsrc) ? kNearest : (s.linearFilter ? kLinear : kNearest);
            const uint64_t clamp = c.clamp;
            const GLint wu = (clamp & 3u) == 0u ? kRepeat : kClampToEdge, wv = ((clamp >> 2) & 3u) == 0u ? kRepeat : kClampToEdge;
            if (zsrc)
            {
                g.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
                g.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
                g.TexParameteri(kTexture2D, kTextureWrapS, wu);
                g.TexParameteri(kTexture2D, kTextureWrapT, wv);
            }
            else
            {
                GLint minFilter = filter;
                GLint magFilter = filter;
                float anisoVal = 1.0f;
                const bool enable3dMips = !src && !rsrc && !effectiveIndexed && !is2dSprite &&
                                          (wantMip3d || (wantAniso > 1 && g.TexParameterf && maxHwAniso > 1.0f)) &&
                                          g.GenerateMipmap != nullptr;
                if (enable3dMips)
                {
                    if (decoded3dMipId == 0u)
                    {
                        if (replacementTexId != 0u)
                        {
                            if (mippedReplacements.insert(replacementTexId).second)
                                g.GenerateMipmap(kTexture2D);
                        }
                        else if (!tex.hasMipmaps)
                        {
                            g.GenerateMipmap(kTexture2D);
                            tex.hasMipmaps = true;
                        }
                    }
                    minFilter = kLinearMipmapLinear;
                    magFilter = kLinear;
                    anisoVal = (wantAniso > 1 && g.TexParameterf && maxHwAniso > 1.0f) ? std::min<float>(static_cast<float>(wantAniso), maxHwAniso) : 1.0f;
                }
                applyTexParamsById(unit0Tex, minFilter, magFilter, wu, wv, anisoVal);
            }
            // PCSX2 HalfPixelOffset::Special (SLPM-66447 halfPixelOffset: 2): only shift upscaled RT
            // sprites when FST U0 aligns to +0.5 (point) or +1.0 (linear), avoiding recursive bloom drift.
            if (src != nullptr && !rsrc && !zsrc && src->targetScale > 1.01f &&
                s.prim.type == GS_PRIM_SPRITE && s.prim.fst && rt.fbp != src->fbp &&
                basara::settings::halfPixelBloom() && !verts.empty())
            {
                const float u0 = verts[0].u;
                const float sScale = src->targetScale;
                if (!s.linearFilter && std::fabs(u0 - 0.5f) < 0.02f)
                    halfBloomOff = 0.5f * (1.0f - 1.0f / sScale);
                else if (s.linearFilter && std::fabs(u0 - 1.0f) < 0.02f)
                    halfBloomOff = 1.0f - 1.0f / sScale;
            }
            // When sampling a render target whose backing FBO is larger than TEX0 TW/TH (e.g. fbp=160 reused
            // at fbw=2 after fbw=4, or height 256 inside a 512px FBO), GL_CLAMP_TO_EDGE clamps to src->pxW/pxH
            // instead of TEX0/REGION_CLAMP, bleeding stale pixels across the edge during post-process blurs.
            if (src != nullptr && !rsrc && !zsrc && !verts.empty())
            {
                const uint32_t wms = static_cast<uint32_t>(clamp & 3u);
                const uint32_t wmt = static_cast<uint32_t>((clamp >> 2) & 3u);
                const float pad = s.linearFilter ? (0.5f / std::max(src->targetScale, 1.0f)) : 0.0f;
                const float ptHi = s.linearFilter ? (1.0f - pad) : 0.999f;
                bool clampU = false, clampV = false;
                float loU = -1e9f, hiU = 1e9f, loV = -1e9f, hiV = 1e9f;
                if (wms == 1u && s.textureWidth < src->pxW)
                {
                    clampU = true;
                    loU = std::max(0.0f, pad - halfBloomOff);
                    hiU = std::max(loU, static_cast<float>(s.textureWidth) - pad - halfBloomOff);
                }
                else if (wms == 2u)
                {
                    const uint32_t minU = static_cast<uint32_t>((clamp >> 4) & 0x3FFu);
                    const uint32_t maxU = static_cast<uint32_t>((clamp >> 14) & 0x3FFu);
                    if (maxU >= minU)
                    {
                        clampU = true;
                        loU = std::max(0.0f, static_cast<float>(minU) + pad - halfBloomOff);
                        hiU = std::max(loU, static_cast<float>(maxU) + ptHi - halfBloomOff);
                    }
                }
                if (wmt == 1u && s.textureHeight < src->pxH)
                {
                    clampV = true;
                    loV = std::max(0.0f, pad - halfBloomOff);
                    hiV = std::max(loV, static_cast<float>(s.textureHeight) - pad - halfBloomOff);
                }
                else if (wmt == 2u)
                {
                    const uint32_t minV = static_cast<uint32_t>((clamp >> 24) & 0x3FFu);
                    const uint32_t maxV = static_cast<uint32_t>((clamp >> 34) & 0x3FFu);
                    if (maxV >= minV)
                    {
                        clampV = true;
                        loV = std::max(0.0f, static_cast<float>(minV) + pad - halfBloomOff);
                        hiV = std::max(loV, static_cast<float>(maxV) + ptHi - halfBloomOff);
                    }
                }
                if (clampU || clampV)
                {
                    if (!useScratchVerts)
                    {
                        flippedZBuf = verts;
                        useScratchVerts = true;
                    }
                    for (HwVertex &v : flippedZBuf)
                    {
                        if (clampU)
                        {
                            v.cu0 = std::max(v.cu0, loU);
                            v.cu1 = std::min(v.cu1, hiU);
                            if (v.cu0 > v.cu1)
                                v.cu0 = v.cu1 = std::clamp(v.cu0, loU, hiU);
                        }
                        if (clampV)
                        {
                            v.cv0 = std::max(v.cv0, loV);
                            v.cv1 = std::min(v.cv1, hiV);
                            if (v.cv0 > v.cv1)
                                v.cv0 = v.cv1 = std::clamp(v.cv0, loV, hiV);
                        }
                    }
                }
            }
        }
        static const bool failTintEnv = std::getenv("GOW_GS_HW_FAILTINT") != nullptr;
        const bool useFast = (fastProgram != 0u) && !date && !zAlias && !zAliasWrite &&
                             !softBlend && hwBlendMode == 0 && !twoPassInvSub &&
                             !rsrc && !zsrc && !wantSpriteXbr && !effectiveIndexed && !failTintEnv;
        useProgram(useFast ? fastProgram : program);
        activeUCache = useFast ? &fastUCache : &uCache;
        UniformCache &uc = *activeUCache;
        if (!uc.valid)
        {
            g.Uniform1f(useFast ? fastLocs.blendScale : locBlendScale, 1.0f / 128.0f);
            g.Uniform1i(useFast ? fastLocs.tex : locTex, 0);
            if (!useFast)
            {
                g.Uniform1i(locDest, 4);
                g.Uniform1i(locIdxPalette, 5);
            }
        }
        uSet2f(useFast ? fastLocs.invSize : locInvSize, uc.invW, uc.invH, 1.0f / rt.pxW, 1.0f / rt.pxH);
        uSet1i(useFast ? fastLocs.tme : locTme, uc.tme, s.prim.tme ? 1 : 0);
        uSet1i(useFast ? fastLocs.fst : locFst, uc.fst, s.prim.fst ? 1 : 0);
        uSet1i(useFast ? fastLocs.iip : locIip, uc.iip, s.prim.iip ? 1 : 0);
        uSet1i(useFast ? fastLocs.tfx : locTfx, uc.tfx, c.tex0.tfx);
        uSet1i(useFast ? fastLocs.tcc : locTcc, uc.tcc, c.tex0.tcc);
        uSet1i(useFast ? fastLocs.fba : locFba, uc.fba, fbaActive ? 1 : 0);
        if (fbaActive)
            ++stats.fbaDraws;
        if (!useFast)
        {
            uSet1i(locDate, uc.date, date ? 1 : 0);
            uSet1i(locDatm, uc.datm, ((c.test >> 15) & 1u) != 0u ? 1 : 0);
            uSet1i(locSwBlend, uc.swBlend, zAliasWrite ? 0 : (softBlend ? 1 : (wrapCount ? 0 : hwBlendMode)));
            uSet1i(locColClamp, uc.colClamp, (s.colclamp & 1u) != 0u ? 1 : 0);
            uSet1i(locPabe, uc.pabe, pabeActive ? 1 : 0);
            if (pabeActive)
                ++stats.pabeDraws;
            uSet4i(locAbcd, uc.abcd, static_cast<GLint>(al & 3u), static_cast<GLint>((al >> 2) & 3u), static_cast<GLint>((al >> 4) & 3u), static_cast<GLint>((al >> 6) & 3u));
            uSet1f(locFix, uc.fix, static_cast<float>((al >> 32) & 0xFFu));
            uSet1i(locZAlias, uc.zAlias, zAlias ? 1 + static_cast<GLint>(ztst) : 0);
            uSet1i(locZAliasWrite, uc.zAliasWrite, zAliasWrite ? 1 : 0);
            uSet1f(locZAliasMax, uc.zAliasMax, zMaxFor(c.zbuf.psm));
        }
        if (s.prim.tme)
        {
            uSet1i(useFast ? fastLocs.linear : locLinear, uc.linear, s.linearFilter ? 1 : 0);
            uSet1i(useFast ? fastLocs.rtTex24 : locRtTex24, uc.rtTex24, !(src || rsrc) ? 0 : c.tex0.psm == GS_PSM_CT24 ? 1 : family16(c.tex0.psm) ? 2 : 0);
            uSet1f(useFast ? fastLocs.ta0 : locTa0, uc.ta0, static_cast<float>(s.texa.ta0));
            uSet1f(useFast ? fastLocs.ta1 : locTa1, uc.ta1, static_cast<float>(s.texa.ta1));
            uSet1i(useFast ? fastLocs.aem : locAem, uc.aem, s.texa.aem ? 1 : 0);
            uSet2f(useFast ? fastLocs.texDim : locTexDim, uc.texDimW, uc.texDimH, static_cast<float>(std::max<uint16_t>(s.textureWidth, 1)), static_cast<float>(std::max<uint16_t>(s.textureHeight, 1)));
            if (zsrc)
                uSet2f(useFast ? fastLocs.texSize : locTexSize, uc.texSizeW, uc.texSizeH, static_cast<float>(zsrc->pxW), static_cast<float>(zsrc->pxH));
            else if (src)
                uSet2f(useFast ? fastLocs.texSize : locTexSize, uc.texSizeW, uc.texSizeH, static_cast<float>(src->pxW), static_cast<float>(src->pxH));
            else
                uSet2f(useFast ? fastLocs.texSize : locTexSize, uc.texSizeW, uc.texSizeH, static_cast<float>(resolvedTexW), static_cast<float>(resolvedTexH));
            uSet1f(useFast ? fastLocs.rtHalfOffset : locRtHalfOffset, uc.rtHalfOffset, halfBloomOff);
            if (!useFast)
            {
                uSet1i(locIndexed, uc.indexed, effectiveIndexed ? 1 : 0);
                uSet1i(locAniso, uc.aniso, (effectiveIndexed && wantAniso > 1) ? wantAniso : 0);
                uSet1i(locSpriteUpscale, uc.spriteUpscale, wantSpriteXbr ? 1 : 0);
                const uint64_t clamp = c.clamp;
                uSet4i(locWrap, uc.wrap, (clamp & 3u) == 0u ? 0 : 1, ((clamp >> 2) & 3u) == 0u ? 0 : 1, 0, 0);
                uSet1i(locZTex, uc.zTex, !zsrc ? 0 : c.tex0.psm == 0x32 || c.tex0.psm == 0x3A ? 16 : c.tex0.psm == 0x31 ? 24 : 32);
                uSet1f(locZMax, uc.zMax, zsrc ? zMaxFor(static_cast<uint8_t>(c.tex0.psm)) : 1.0f);
                uSet1i(locReinterp, uc.reinterp, rsrc ? 1 : 0);
                if (rsrc)
                    setupReinterpret(s, *rsrc);
            }
        }
        else if (!useFast)
            uSet1i(locSpriteUpscale, uc.spriteUpscale, 0);
        ++rt.version;
        rt.lastDrawSeq = ++writeSeq;
        if (!verts.empty() && rt.fbw >= 8u && !isRtSample && (!s.prim.tme || basara::settings::isHud43Active()))
        {
            float vMinX = 1e9f, vMaxX = -1e9f, vMinY = 1e9f, vMaxY = -1e9f, vMinZ = 2.0f, vMaxZ = -1.0f;
            float maxVertRgb = 0.0f;
            for (const HwVertex &v : verts)
            {
                vMinX = std::min(vMinX, v.x);
                vMaxX = std::max(vMaxX, v.x);
                vMinY = std::min(vMinY, v.y);
                vMaxY = std::max(vMaxY, v.y);
                vMinZ = std::min(vMinZ, v.z);
                vMaxZ = std::max(vMaxZ, v.z);
                maxVertRgb = std::max(maxVertRgb, std::max({v.r, v.g, v.b}));
            }
            const float fbW = static_cast<float>(rt.pxW);
            const bool flatZ = (vMaxZ - vMinZ) <= 1e-5f;
            const bool nearUiZ = flatZ && vMinZ >= 0.999f;
            const bool fullWidthPass = (vMinX <= 8.0f && vMaxX >= fbW - 8.0f);
            const bool screenBoundedOverlay = (vMinX >= -8.0f && vMaxX <= fbW + 8.0f && vMinY >= -8.0f && vMaxY <= 232.0f);
            const bool darkDimOverlay = (maxVertRgb <= 48.0f);
            if (!s.prim.tme && !c.zbuf.zmask && !s.prim.abe && ztst == 1u && fullWidthPass)
            {
                hudFullScreenOverlay = false;
                rt.has3dDepth = false;
                rt.ssaoApplied = false;
                rt.hdrBloomApplied = false;
            }
            else if (!s.prim.tme && c.zbuf.zmask && nearUiZ && verts.size() >= 18u &&
                     fullWidthPass && screenBoundedOverlay && darkDimOverlay &&
                     vMinY <= 8.0f && (vMaxY - vMinY) >= 180.0f)
                hudFullScreenOverlay = true;

            const bool alwaysFlatUi = flatZ && ztst == 1u && s.prim.tme;
            const bool fullHeightWipe = !s.prim.tme && vMinY <= 8.0f && vMaxY >= 216.0f && (vMaxX - vMinX) >= 180.0f;
            if (basara::settings::isHud43Active() && !hudFullScreenOverlay && c.zbuf.zmask &&
                (nearUiZ || alwaysFlatUi) && !fullWidthPass && !fullHeightWipe)
            {
                if (!useScratchVerts)
                {
                    flippedZBuf = verts;
                    useScratchVerts = true;
                }
                const float centerX = fbW * 0.5f;
                const float half = 0.5f / dstScale;
                const float hudScale = basara::settings::widescreenHorizontalScale();
                for (HwVertex &v : flippedZBuf)
                    v.x = centerX + (v.x - half - centerX) * hudScale + half;
                if (sx0 > 0 || static_cast<int>(c.scissor.x1) + 1 < static_cast<int>(rt.pxW))
                {
                    const float nsx0 = centerX + (static_cast<float>(sx0) - centerX) * hudScale;
                    const float nsx1 = centerX + (static_cast<float>(c.scissor.x1) + 1.0f - centerX) * hudScale;
                    setScissorRect(static_cast<GLint>(std::floor(nsx0 * dstScale)), static_cast<GLint>(std::floor(sy0 * dstScale)),
                                   static_cast<GLsizei>(std::ceil(std::max(0.0f, nsx1 - nsx0) * dstScale)),
                                   static_cast<GLsizei>(std::ceil(sh * dstScale)));
                }
            }
        }
        const std::vector<HwVertex> &dverts = useScratchVerts ? flippedZBuf : verts;
        {
            // real extent of what was drawn (vertices clipped to the scissor), not the scissor itself
            float minX = 1e9f, minY = 1e9f, maxX = 0.0f, maxY = 0.0f;
            for (const HwVertex &v : dverts)
            {
                minX = std::min(minX, v.x);
                minY = std::min(minY, v.y);
                maxX = std::max(maxX, v.x);
                maxY = std::max(maxY, v.y);
            }
            const uint32_t bx = static_cast<uint32_t>(std::min<float>(std::max(maxX, 0.0f), static_cast<float>(c.scissor.x1 + 1u)));
            const uint32_t by = static_cast<uint32_t>(std::min<float>(std::max(maxY, 0.0f), static_cast<float>(c.scissor.y1 + 1u)));
            rt.usedW = std::max<uint32_t>(rt.usedW, std::min<uint32_t>(bx, rt.pxW));
            rt.usedH = std::max<uint32_t>(rt.usedH, std::min<uint32_t>(by, rt.pxH));
            const uint32_t xLo = static_cast<uint32_t>(std::max<float>(minX, static_cast<float>(c.scissor.x0)));
            const uint32_t yLo = static_cast<uint32_t>(std::max<float>(minY, static_cast<float>(c.scissor.y0)));
            if (bx > xLo && by > yLo)
            {
                const uint32_t xHi = bx - 1u;
                const uint32_t yHi = by - 1u;
                const uint32_t pr = pageRowsFor(rt.psm);
                const uint32_t rLo = std::min<uint32_t>(yLo / pr, 31u);
                const uint32_t rHi = std::min<uint32_t>(yHi / pr, 31u);
                const uint32_t cLo = xLo / 64u;
                const uint32_t cHi = xHi / 64u;
                for (uint32_t r = rLo; r <= rHi; ++r)
                {
                    if (cHi >= 16u)
                        rt.rowDrawSeq[r] = rt.lastDrawSeq;
                    for (uint32_t col = cLo; col <= std::min<uint32_t>(cHi, 15u); ++col)
                        rt.pageDrawSeq[r][col] = rt.lastDrawSeq;
                }
            }
        }
        if (zwrite && ((c.test >> 16) & 1u) != 0u)
        {
            rt.lastDepthSeq = rt.lastDrawSeq;
            if (rt.fbw >= 8u && rt.depth != 0u && !zAlias && ztst >= 2u && !earlyIs2dSprite)
            {
                rt.has3dDepth = true;
                rt.lastZpsm = c.zbuf.psm;
            }
        }
        appendVertices(dverts);

        const bool ate = (c.test & 1u) != 0u;
        const uint32_t atst = static_cast<uint32_t>((c.test >> 1) & 7u), aref = static_cast<uint32_t>((c.test >> 4) & 0xFFu);
        const uint32_t afail = static_cast<uint32_t>((c.test >> 12) & 3u);
        uSet1i(useFast ? fastLocs.ate : locAte, uc.ate, ate ? 1 : 0);
        uSet1i(useFast ? fastLocs.atst : locAtst, uc.atst, static_cast<GLint>(atst));
        uSet1i(useFast ? fastLocs.aref : locAref, uc.aref, static_cast<GLint>(aref));
        static const bool forceNoTest = std::getenv("GOW_GS_HW_NOATEST") != nullptr;
        uSet1i(useFast ? fastLocs.pass : locPass, uc.pass, (ate && !forceNoTest) ? 1 : 0);
        if (!useFast)
            uSet1i(locFailTint, uc.failTint, 0);
        uc.valid = true;
        static const int traceAt = std::getenv("GOW_GS_HW_DEPTHTRACE") ? std::atoi(std::getenv("GOW_GS_HW_DEPTHTRACE")) : -1;
        const bool tracing = traceAt >= 0 && presentCount >= traceAt && presentCount < traceAt + 1 && rt.depth && rt.fbp == 0;
        const auto depthStats = [&](const char *when)
        {
            std::vector<float> dz(static_cast<size_t>(rt.glW) * rt.glH);
            g.BindFramebuffer(kFramebuffer, rt.fbo);
            g.ReadPixels(0, 0, rt.glW, rt.glH, kDepthComponent, kFloat, dz.data());
            double mx = 0.0;
            size_t nz = 0;
            for (float v : dz) { mx = std::max<double>(mx, v); nz += v > 0.0f; }
            std::fprintf(stderr, "[gs-hw-depth] batch %d %s: max=%.3f nonzero=%zu/%zu (this batch z=%.3f zmsk=%d ztst=%u verts=%zu tbp=%x)\n", frameBatch, when, mx, nz, dz.size(),
                         verts[0].z, c.zbuf.zmask ? 1 : 0, ztst, verts.size(), c.tex0.tbp0);
        };
        if (tracing) depthStats("before");
        // GOW_GS_HW_VOLTRACE=<n>: the first n COLCLAMP=0 draws (shadow volumes): vertex depth sent (after the Z-inversion
        // flip), the depth buffer under the volume's bounding box, the depth test and the blend path
        static const int volTrace = std::getenv("GOW_GS_HW_VOLTRACE") ? std::atoi(std::getenv("GOW_GS_HW_VOLTRACE")) : 0;
        static int volTraced = 0;
        int volBox[4] = {0, -1, 0, -1};
        if ((s.colclamp & 1u) == 0u && zInv && volTraced < volTrace && rt.depth)
        {
            ++volTraced;
            float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, z0 = 2.0f, z1 = -1.0f;
            for (const HwVertex &v : dverts)
                x0 = std::min(x0, v.x), x1 = std::max(x1, v.x), y0 = std::min(y0, v.y), y1 = std::max(y1, v.y), z0 = std::min(z0, v.z), z1 = std::max(z1, v.z);
            const int bx0 = std::max(0, static_cast<int>(x0 * dstScale)), bx1 = std::min(static_cast<int>(rt.glW) - 1, static_cast<int>(x1 * dstScale));
            const int by0 = std::max(0, static_cast<int>(y0 * dstScale)), by1 = std::min(static_cast<int>(rt.glH) - 1, static_cast<int>(y1 * dstScale));
            volBox[0] = bx0, volBox[1] = bx1, volBox[2] = by0, volBox[3] = by1;
            size_t trisDown = 0, trisUp = 0;
            for (size_t i = 2; i < dverts.size(); i += 3)
                (dverts[i].g >= 128.0f ? trisDown : trisUp) += 1;
            std::fprintf(stderr, "[gs-hw-vol]   triangles G>=128 %zu, G<128 %zu\n", trisDown, trisUp);
            float d0 = 2.0f, d1 = -1.0f;
            if (bx1 >= bx0 && by1 >= by0)
            {
                std::vector<float> dz(static_cast<size_t>(bx1 - bx0 + 1) * (by1 - by0 + 1));
                g.BindFramebuffer(kFramebuffer, rt.fbo);
                g.ReadPixels(bx0, by0, bx1 - bx0 + 1, by1 - by0 + 1, kDepthComponent, kFloat, dz.data());
                for (float v : dz)
                    d0 = std::min(d0, v), d1 = std::max(d1, v);
            }
            std::fprintf(stderr, "[gs-hw-vol] batch %d verts=%zu zInv=%d ztst=%u vertex z %.6f-%.6f (x %.0f-%.0f y %.0f-%.0f) depth under it %.6f-%.6f softBlend=%d wrapCount=%d zbp=%x attached=%x\n",
                         frameBatch, dverts.size(), zInv ? 1 : 0, ztst, z0, z1, x0, x1, y0, y1, d0, d1, softBlend ? 1 : 0, wrapCount ? 1 : 0,
                         c.zbuf.zbp, rt.zbp);
        }
        setColorMask(mr != kFalse, mg != kFalse, mb != kFalse, ma != kFalse);
        setDepthMask(zwrite);
        if (softBlend && !zAliasWrite)
        {
            const size_t tris = verts.size() / 3u;
            size_t issued = 0;
            if (!wrapGroupOn)
            {
                for (size_t i = 0; i + 3 <= verts.size(); i += 3)
                {
                    if (i != 0)
                    {
                        g.TextureBarrier();
                        ++stats.barriers;
                    }
                    g.DrawArrays(kTriangles, static_cast<GLint>(i), 3);
                }
                issued = tris;
            }
            else
            {
                const float sx = rt.pxW ? static_cast<float>(rt.glW) / static_cast<float>(rt.pxW) : dstScale;
                const float sy = rt.pxH ? static_cast<float>(rt.glH) / static_cast<float>(rt.pxH) : dstScale;
                constexpr size_t kMaxGroup = 64;
                int rects[kMaxGroup][4];
                size_t groupStart = 0, groupSize = 0;
                for (size_t t = 0; t < tris; ++t)
                {
                    const HwVertex *v = &dverts[t * 3u];
                    float x0 = v[0].x, x1 = v[0].x, y0 = v[0].y, y1 = v[0].y;
                    for (int k = 1; k < 3; ++k)
                        x0 = std::min(x0, v[k].x), x1 = std::max(x1, v[k].x), y0 = std::min(y0, v[k].y), y1 = std::max(y1, v[k].y);
                    const bool finite = std::isfinite(x0) && std::isfinite(x1) && std::isfinite(y0) && std::isfinite(y1);
                    const int r0 = finite ? static_cast<int>(std::floor(std::max(-1.0e6f, x0 * sx))) - 2 : 0;
                    const int r1 = finite ? static_cast<int>(std::ceil(std::min(1.0e6f, x1 * sx))) + 2 : 0;
                    const int r2 = finite ? static_cast<int>(std::floor(std::max(-1.0e6f, y0 * sy))) - 2 : 0;
                    const int r3 = finite ? static_cast<int>(std::ceil(std::min(1.0e6f, y1 * sy))) + 2 : 0;
                    bool touches = !finite || groupSize == kMaxGroup;
                    for (size_t j = 0; j < groupSize && !touches; ++j)
                        touches = r0 <= rects[j][1] && rects[j][0] <= r1 && r2 <= rects[j][3] && rects[j][2] <= r3 &&
                                  !wrapTrianglesDisjoint(v, &dverts[(groupStart + j) * 3u], sx, sy);
                    if (touches && groupSize != 0)
                    {
                        g.DrawArrays(kTriangles, static_cast<GLint>(groupStart * 3u), static_cast<GLsizei>(groupSize * 3u));
                        ++issued;
                        g.TextureBarrier();
                        ++stats.barriers;
                        groupStart = t;
                        groupSize = 0;
                    }
                    if (!finite)
                    {
                        g.DrawArrays(kTriangles, static_cast<GLint>(t * 3u), 3);
                        ++issued;
                        if (t + 1 < tris)
                        {
                            g.TextureBarrier();
                            ++stats.barriers;
                        }
                        groupStart = t + 1;
                        continue;
                    }
                    rects[groupSize][0] = r0, rects[groupSize][1] = r1, rects[groupSize][2] = r2, rects[groupSize][3] = r3;
                    ++groupSize;
                }
                if (groupSize != 0)
                {
                    g.DrawArrays(kTriangles, static_cast<GLint>(groupStart * 3u), static_cast<GLsizei>(groupSize * 3u));
                    ++issued;
                }
            }
            ++stats.wrapBatches;
            stats.wrapTris += tris;
            stats.wrapDraws += issued;
        }
        else
            g.DrawArrays(kTriangles, 0, static_cast<GLsizei>(verts.size()));
        if (twoPassInvSub && !zAliasWrite)
        {
            uSet1i(locSwBlend, uCache.swBlend, 0);
            setBlendFuncEq(kFuncReverseSubtract, kFuncAdd, kSrc1Alpha, kOne, kOne, kZero);
            setColorMask(mr != kFalse, mg != kFalse, mb != kFalse, false);
            g.DrawArrays(kTriangles, 0, static_cast<GLsizei>(verts.size()));
        }
        if (volBox[1] >= volBox[0] && volBox[3] >= volBox[2])
        {
            const int w = volBox[1] - volBox[0] + 1, h = volBox[3] - volBox[2] + 1;
            std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4u);
            g.PixelStorei(kPackAlignment, 1);
            g.ReadPixels(volBox[0], volBox[2], w, h, kRgba, kUnsignedByte, px.data());
            size_t below = 0, above = 0, equal = 0;
            for (size_t i = 1; i < px.size(); i += 4)
                (px[i] < 127 ? below : px[i] > 127 ? above : equal) += 1;
            std::fprintf(stderr, "[gs-hw-vol]   after: G<127 %zu, G>127 %zu, G=127 %zu\n", below, above, equal);
        }
        static const bool noFailPass = std::getenv("GOW_GS_HW_NOFAIL") != nullptr;
        if (ate && afail != 0u && !noFailPass)
        {
            // failing fragments: 1 FB_ONLY (colour+alpha, no Z), 2 ZB_ONLY (Z only), 3 RGB_ONLY (colour, no alpha, no Z)
            uSet1i(useFast ? fastLocs.pass : locPass, uc.pass, 2);
            if (!useFast)
                uSet1i(locFailTint, uc.failTint, (failTintEnv && afail == 3u && s.prim.tme && c.frame.fbp == 0u) ? 1 : 0);
            if (afail == 1u) { setDepthMask(false); }
            else if (afail == 2u) { setColorMask(false, false, false, false); }
            else { setDepthMask(false); setColorMask(mr != kFalse, mg != kFalse, mb != kFalse, false); }
            g.DrawArrays(kTriangles, 0, static_cast<GLsizei>(verts.size()));
        }
        ++stats.batches;
        // Scissor stays enabled across draw batches (72-gs-batch-prelude); non-draw paths call setScissorTest(false).
        static const int rtDumpAt = std::getenv("GOW_GS_HW_RTDUMP") ? std::atoi(std::getenv("GOW_GS_HW_RTDUMP")) : -1;
        static const double rtDumpSec = std::getenv("GOW_GS_HW_RTDUMPAT") ? std::atof(std::getenv("GOW_GS_HW_RTDUMPAT")) : -1.0;
        static const auto rtT0 = std::chrono::steady_clock::now();
        static int rtDumpPresent = -1;
        // GOW_GS_HW_RTDUMPRANGE=a-b: batches of that frame to dump (default 26-46)
        static const char *rtRange = std::getenv("GOW_GS_HW_RTDUMPRANGE");
        static const int rtDumpLo = rtRange ? std::atoi(rtRange) : 26;
        static const int rtDumpHi = rtRange && std::strchr(rtRange, '-') ? std::atoi(std::strchr(rtRange, '-') + 1) : 46;
        // GOW_GS_HW_RTDUMPFBP=<n>: dump that render target instead of fbp 0 / 208
        static const long rtDumpFbp = std::getenv("GOW_GS_HW_RTDUMPFBP") ? std::strtol(std::getenv("GOW_GS_HW_RTDUMPFBP"), nullptr, 0) : -1;
        static std::vector<bool> rtDumped(1024, false); // with the GOW_GS_HW_DUMP window: the first frame that reaches a batch wins
        if (rtDumpSec >= 0.0 && rtDumpPresent < 0 && frameBatch == 1 && std::chrono::duration<double>(std::chrono::steady_clock::now() - rtT0).count() >= rtDumpSec)
            rtDumpPresent = presentCount;
        if (((rtDumpAt >= 0 && presentCount == rtDumpAt) || (rtDumpPresent >= 0 && presentCount >= rtDumpPresent && presentCount <= rtDumpPresent + 1) || (rtRange && dumpPresents >= 0 && presentCount >= dumpPresents && presentCount < dumpPresents + 3 && !rtDumped[frameBatch & 1023])) && (rtDumpFbp >= 0 ? static_cast<long>(rt.fbp) == rtDumpFbp : (rt.fbp == 0 || rt.fbp == 208)) && frameBatch >= rtDumpLo && frameBatch <= rtDumpHi)
        {
            std::vector<uint8_t> px(static_cast<size_t>(rt.glW) * rt.glH * 4u);
            g.BindFramebuffer(kFramebuffer, rt.fbo);
            g.PixelStorei(kPackAlignment, 1);
            g.ReadPixels(0, 0, rt.glW, rt.glH, kRgba, kUnsignedByte, px.data());
            char name[64];
            std::snprintf(name, sizeof(name), "gs_hw_rt%u_p%d_b%03d.ppm", rt.fbp, presentCount, frameBatch);
            rtDumped[frameBatch & 1023] = true;
            if (FILE *f = std::fopen(name, "wb"))
            {
                std::fprintf(f, "P6 %u %u 255 ", rt.glW, rt.glH);
                for (size_t i = 0; i + 3 < px.size(); i += 4)
                    std::fwrite(&px[i], 1, 3, f);
                std::fclose(f);
            }
            std::snprintf(name, sizeof(name), "gs_hw_rt%u_p%d_b%03d_a.pgm", rt.fbp, presentCount, frameBatch);
            if (FILE *f = std::fopen(name, "wb")) // alpha (the shadow mask reaches the darken pass through it)
            {
                std::fprintf(f, "P5 %u %u 255 ", rt.glW, rt.glH);
                for (size_t i = 3; i < px.size(); i += 4)
                    std::fwrite(&px[i], 1, 1, f);
                std::fclose(f);
            }
        }

        static int errorsShown = 0;
        static const bool errTrace = std::getenv("GOW_GS_HW_ERRTRACE") != nullptr;
        if (errTrace && errorsShown < 8)
            if (const GLenum err = g.GetError())
                std::fprintf(stderr, "[gs-hw] GL error 0x%x after batch %llu\n", err, (unsigned long long)stats.batches), ++errorsShown;
    }

    // GOW-Port: GOW_GS_TEXSRC=1 classifies every texture decode (and target readback) by where its data came from, every
    // 5 s: one upload of the same format and buffer, parts / other formats of uploads, local copies, render targets.
    // Measures what a texture store without the GS memory image must handle (docs/native-port.md, step 5).
    struct UploadRect { uint32_t dbp, dbw, dpsm, x, y, w, h, dir; };
    std::vector<UploadRect> uploadRects;
    std::map<std::string, uint64_t> texSources;
    const bool texSrcDiag = std::getenv("GOW_GS_TEXSRC") != nullptr;
    void noteTransfer(const GSTransferCommand &c)
    {
        if (!texSrcDiag)
            return;
        if (uploadRects.size() > 8192u)
            uploadRects.erase(uploadRects.begin(), uploadRects.begin() + 4096);
        uploadRects.push_back({c.bitbltbuf.dbp, c.bitbltbuf.dbw, c.bitbltbuf.dpsm, c.trxpos.dsax, c.trxpos.dsay,
                               c.trxreg.rrw, c.trxreg.rrh, c.direction});
    }
    void classifyTexture(const GSDrawState &s)
    {
        if (!texSrcDiag)
            return;
        const GSTex0Reg &t = s.context.tex0;
        const uint32_t lo = t.tbp0, hi = lo + spanBlocks(t.psm, t.tbw, std::max<uint32_t>(1u, s.textureHeight), lo);
        const char *what = "none";
        uint32_t otherPsm = 0;
        for (auto it = uploadRects.rbegin(); it != uploadRects.rend(); ++it)
        {
            const UploadRect &u = *it;
            const uint32_t ulo = u.dbp, uhi = ulo + spanBlocks(u.dpsm, u.dbw, u.y + u.h, ulo);
            if (!(ulo < hi && lo < uhi))
                continue;
            if (u.dir == 2u)
                what = "local-copy";
            else if (u.dpsm != t.psm)
                what = "upload-other-psm", otherPsm = u.dpsm;
            else if (u.dbp == t.tbp0 && u.dbw == t.tbw && u.x == 0u && u.y == 0u && u.w >= s.textureWidth && u.h >= s.textureHeight)
                what = "upload-exact";
            else
                what = "upload-same-psm-part";
            break;
        }
        char key[96];
        std::snprintf(key, sizeof(key), "%s psm=%02x%s", what, t.psm, otherPsm ? (std::string(" from ") + std::to_string(otherPsm)).c_str() : "");
        ++texSources[key];
        if (t.tbp0 == 0x1400u)
        {
            static uint32_t c1400 = 0u;
            if (c1400 < 128u)
            {
                ++c1400;
                std::fprintf(stderr, "[gs-hw-texsrc-1400] #%u %s psm=0x%02x tbw=%u %ux%u cbp=0x%x blocks=%u..%u rt160=%p\n",
                             c1400, what, t.psm, t.tbw, s.textureWidth, s.textureHeight, s.context.tex0.cbp,
                             lo, hi, static_cast<const void *>(findTarget(160u)));
            }
        }
    }

    void reportStats()
    {
        if (texSrcDiag)
        {
            static auto last = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            if (now - last >= std::chrono::seconds(5))
            {
                last = now;
                for (const auto &kv : texSources)
                    std::fprintf(stderr, "[gs-texsrc] %s x%llu\n", kv.first.c_str(), static_cast<unsigned long long>(kv.second));
                texSources.clear();
            }
        }
        {
            ps2x::bug_catcher::GsHwTelemetrySnapshot snap{};
            snap.draws = stats.draws;
            snap.batches = stats.batches;
            snap.shuffles = stats.shuffles;
            snap.skippedPsm = stats.skippedPsm;
            snap.skippedPrim = stats.skippedPrim;
            snap.unsupportedBlend = stats.unsupportedBlend;
            snap.softBlendBatches = stats.softBlendBatches;
            snap.ringWraps = stats.ringWraps;
            snap.ringStalls = stats.ringStalls;
            snap.oversizedBatches = stats.oversizedBatches;
            snap.barriers = stats.barriers;
            snap.zbpChanges = stats.zbpChanges;
            snap.zbpFallback = stats.zbpFallback;
            snap.depthTextures = stats.depthTextures;
            snap.textureBytes = textureBytes;
            snap.textureEvictions = textureEvictions;
            snap.shaderErrors = stats.shaderErrors;
            snap.lastSkipReason = stats.lastSkipReason;
            snap.lastShaderError = stats.lastShaderError;
            ps2x::bug_catcher::updateGsHwTelemetry(snap);

            if (stats.skippedPrim > 0u && !stats.alertedSkippedPrim)
            {
                stats.alertedSkippedPrim = true;
                ps2x::bug_catcher::reportGsAnomaly(ps2x::bug_catcher::TriggerKind::GsSkippedPrim,
                                                  stats.skippedPrim,
                                                  "skippedPrim=0->" + std::to_string(stats.skippedPrim) +
                                                      (stats.lastSkipReason.empty() ? "" : (" (" + stats.lastSkipReason + ")")));
            }
            if (stats.skippedPsm > 0u && !stats.alertedSkippedPsm)
            {
                stats.alertedSkippedPsm = true;
                ps2x::bug_catcher::reportGsAnomaly(ps2x::bug_catcher::TriggerKind::GsSkippedPsm,
                                                  stats.skippedPsm,
                                                  "skippedPsm=0->" + std::to_string(stats.skippedPsm) +
                                                      (stats.lastSkipReason.empty() ? "" : (" (" + stats.lastSkipReason + ")")));
            }
            if (stats.unsupportedBlend > 0u && !stats.alertedUnsupportedBlend)
            {
                stats.alertedUnsupportedBlend = true;
                ps2x::bug_catcher::reportGsAnomaly(ps2x::bug_catcher::TriggerKind::GsUnsupportedBlend,
                                                  stats.unsupportedBlend,
                                                  "unsupportedBlend=0->" + std::to_string(stats.unsupportedBlend));
            }
            if (stats.ringStalls > 0u && !stats.alertedRingStall)
            {
                stats.alertedRingStall = true;
                ps2x::bug_catcher::reportGsAnomaly(ps2x::bug_catcher::TriggerKind::GsRingStall,
                                                  stats.ringStalls,
                                                  "ringStalls=0->" + std::to_string(stats.ringStalls));
            }
            if (stats.oversizedBatches > 0u && !stats.alertedOversized)
            {
                stats.alertedOversized = true;
                ps2x::bug_catcher::reportGsAnomaly(ps2x::bug_catcher::TriggerKind::GsOversizedBatch,
                                                  stats.oversizedBatches,
                                                  "oversizedBatches=0->" + std::to_string(stats.oversizedBatches));
            }
        }
        if (!statsEnabled)
            return;
        const auto now = std::chrono::steady_clock::now();
        if (now - stats.last < std::chrono::seconds(5))
            return;
        stats.last = now;
        std::fprintf(stderr, "[gs-hw] shuffles=%llu draws=%llu batches=%llu texDecodes=%llu texHits=%llu texReuse=%llu xferSkips=%llu xferMemcpy=%llu skippedPsm=%llu skippedPrim=%llu unsupportedBlend=%llu softBlend=%llu barriers=%llu wraps=%llu stalls=%llu oversized=%llu zbpchg=%llu zbpfull=%llu depthTex=%llu texMB=%.1f texEvict=%llu texSub=%llu textures=%zu pool=%zu pts=%llu fba=%llu pabe=%llu | wrap[g=%d b=%llu tri=%llu drw=%llu]\n",
                     (unsigned long long)(stats.shuffles - stats.prevShuffles),
                     (unsigned long long)(stats.draws - stats.prevDraws),
                     (unsigned long long)(stats.batches - stats.prevBatches),
                     (unsigned long long)(stats.texDecodes - stats.prevTexDecodes),
                     (unsigned long long)(stats.texHits - stats.prevTexHits),
                     (unsigned long long)(stats.texReuse - stats.prevTexReuse),
                     (unsigned long long)(stats.xferSkips - stats.prevXferSkips),
                     (unsigned long long)(stats.xferMemcpy - stats.prevXferMemcpy),
                     (unsigned long long)(stats.skippedPsm - stats.prevSkippedPsm),
                     (unsigned long long)(stats.skippedPrim - stats.prevSkippedPrim),
                     (unsigned long long)(stats.unsupportedBlend - stats.prevUnsupportedBlend),
                     (unsigned long long)(stats.softBlendBatches - stats.prevSoftBlendBatches),
                     (unsigned long long)(stats.barriers - stats.prevBarriers),
                     (unsigned long long)(stats.ringWraps - stats.prevRingWraps),
                     (unsigned long long)(stats.ringStalls - stats.prevRingStalls),
                     (unsigned long long)(stats.oversizedBatches - stats.prevOversizedBatches),
                     (unsigned long long)(stats.zbpChanges - stats.prevZbpChanges),
                     (unsigned long long)(stats.zbpFallback - stats.prevZbpFallback),
                     (unsigned long long)(stats.depthTextures - stats.prevDepthTextures),
                     static_cast<double>(textureBytes) / (1024.0 * 1024.0), (unsigned long long)textureEvictions, (unsigned long long)textureReuses,
                     textures.size(), indexContentCache.size(),
                     (unsigned long long)(stats.pointDraws - stats.prevPointDraws),
                     (unsigned long long)(stats.fbaDraws - stats.prevFbaDraws),
                     (unsigned long long)(stats.pabeDraws - stats.prevPabeDraws),
                     wrapGroupOn ? 1 : 0,
                     (unsigned long long)(stats.wrapBatches - stats.prevWrapBatches),
                     (unsigned long long)(stats.wrapTris - stats.prevWrapTris),
                     (unsigned long long)(stats.wrapDraws - stats.prevWrapDraws));
        stats.prevShuffles = stats.shuffles;
        stats.prevDraws = stats.draws;
        stats.prevBatches = stats.batches;
        stats.prevTexDecodes = stats.texDecodes;
        stats.prevTexHits = stats.texHits;
        stats.prevTexReuse = stats.texReuse;
        stats.prevXferSkips = stats.xferSkips;
        stats.prevXferMemcpy = stats.xferMemcpy;
        stats.prevSkippedPsm = stats.skippedPsm;
        stats.prevSkippedPrim = stats.skippedPrim;
        stats.prevUnsupportedBlend = stats.unsupportedBlend;
        stats.prevSoftBlendBatches = stats.softBlendBatches;
        stats.prevBarriers = stats.barriers;
        stats.prevRingWraps = stats.ringWraps;
        stats.prevRingStalls = stats.ringStalls;
        stats.prevOversizedBatches = stats.oversizedBatches;
        stats.prevZbpChanges = stats.zbpChanges;
        stats.prevZbpFallback = stats.zbpFallback;
        stats.prevDepthTextures = stats.depthTextures;
        stats.prevWrapBatches = stats.wrapBatches;
        stats.prevWrapTris = stats.wrapTris;
        stats.prevWrapDraws = stats.wrapDraws;
        stats.prevPointDraws = stats.pointDraws;
        stats.prevFbaDraws = stats.fbaDraws;
        stats.prevPabeDraws = stats.pabeDraws;
    }

    ~Impl()
    {
        if (initialized && context.Shared())
        {
            basaraTextGl.destroy(gl());
            frameLatency.destroy(gl());
            GSGL::DestroyShared(gl());
        }
        else if (initialized)
        {
            basaraTextGl.destroy(gl());
            frameLatency.resetState();
        }
        else
        {
            frameLatency.resetState();
        }
        basara::text_bridge::setGsBackendReady(false);
        shaderCache.close();
        replacements.shutdown();
        clearReplacementGlTextures();
        clearDecoded3dMipCache();
        destroyPostFxResources();
    }

    RenderTarget *findTarget(uint32_t fbp)
    {
        for (RenderTarget &t : targets)
            if (t.fbp == fbp)
                return &t;
        return nullptr;
    }
};

GSHwBackend::GSHwBackend() : m_impl(std::make_unique<Impl>()) {}
GSHwBackend::~GSHwBackend() = default;

void GSHwBackend::Initialize(uint8_t *vram, uint32_t vramSize)
{
    m_impl->vram = vram;
    m_impl->vramSize = vramSize;
    m_impl->store.Initialize(vram, vramSize);
    m_impl->blockUploadSeq.fill(0u);
    m_impl->pageWriteGen.fill(0u);
    m_impl->vramWriteGen = 1u;
    m_impl->resetClutCaches();
    m_impl->clutHash = m_impl->store.ClutHash();
    if (GSGL::HasCapturedHostContext())
    {
        // Create the GL context immediately on the GS worker while the host context is detached
        // so WGL/GLFW texture sharing succeeds before the main thread resumes rendering.
        m_impl->ensure();
    }
}

bool GSHwBackend::UsesSharedPresentation() const
{
    return m_impl->context.Shared() && GSSharedPresent::Active();
}

void GSHwBackend::Reset()
{
    Impl &d = *m_impl;
    d.flushPending();
    d.store.Reset();
    d.blockUploadSeq.fill(0u);
    d.pageWriteGen.fill(0u);
    d.vramWriteGen = 1u;
    d.resetClutCaches();
    d.clutHash = d.store.ClutHash();
    d.invertedZ.clear();
    d.lastHostUploads.clear();
    d.pendingHostXfer.active = false;
    d.clearDecoded3dMipCache();
    for (auto &kv : d.textures)
    {
        kv.second.valid = false;
        kv.second.pixelHashed = false;
    }
    if (ps2x::gs_dump::g_replayActive.load(std::memory_order_relaxed))
    {
        if (d.initialized)
        {
            d.frameLatency.destroy(d.gl());
            for (auto &rt : d.targets)
                d.destroy(rt);
        }
        else
        {
            d.frameLatency.resetState();
        }
        d.targets.clear();
        d.texParamById.clear();
        d.invalidateGlState();
    }
}

void GSHwBackend::Submit(const GSPrimitiveBatch &batch)
{
    if (batch.vertexCount == 0u)
        return;
    Impl &d = *m_impl;
    if (!d.ensure())
        return;
    d.submit(batch);
}

void GSHwBackend::SubmitRun(const GSDrawState &state, const GSVertex *verts, const uint8_t *counts, uint32_t primCount)
{
    if (primCount == 0u || !verts || !counts)
        return;
    Impl &d = *m_impl;
    if (!d.ensure())
        return;
    d.submitRun(state, verts, counts, primCount);
}

void GSHwBackend::LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
{
    Impl &d = *m_impl;
    if (!d.store.CheckAndUpdateCld(tex0))
        return;

    const bool hasPendingDraws = d.havePending && !d.pending.empty();
    if (hasPendingDraws)
    {
        const uint32_t pendLo = d.pendingState.context.frame.fbp * 32u;
        const uint32_t pendHi = pendLo + spanBlocks(d.pendingState.context.frame.psm,
                                                    std::max<uint32_t>(1u, d.pendingState.context.frame.fbw),
                                                    512u);
        if (tex0.cbp >= pendLo && tex0.cbp < pendHi)
            d.flushPending();
    }

    const auto flushPendingIfIndexed = [&d]()
    {
        if (d.havePending && !d.pending.empty() && d.pendingState.prim.tme &&
            (GSCpuInternal::isFourBitIndexedPsm(d.pendingState.context.tex0.psm) ||
             GSCpuInternal::isEightBitIndexedPsm(d.pendingState.context.tex0.psm)))
        {
            d.flushPending();
        }
    };

    // Rare case: CLUT source bytes live in a GPU render target rather than uploaded VRAM.
    if (d.initialized && d.findReinterpretSource(tex0.cbp, tex0.cpsm) != nullptr)
    {
        flushPendingIfIndexed();
        GSTex0Reg forceTex0 = tex0;
        forceTex0.cld = 1u;
        d.store.LoadClut(forceTex0, texclut, [&d](const GSTex0Reg &t, uint32_t width, const uint16_t *xy, uint32_t count, uint32_t *words)
                         { return d.clutFromTarget(t, width, xy, count, words); });
        d.clutHash = d.store.ClutHash();
        d.lastFullClutValid = false;
        d.lastPartialClutValid = false;
        return;
    }

    const bool fourBit = GSCpuInternal::isFourBitIndexedPsm(tex0.psm);
    const bool thirtyTwoBit = tex0.cpsm == GS_PSM_CT32 || tex0.cpsm == GS_PSM_CT24;
    const uint64_t srcGen = (tex0.csm == 0u)
                                ? std::max(d.pageWriteGen[(tex0.cbp >> 5u) & 511u],
                                           d.pageWriteGen[((tex0.cbp >> 5u) + 1u) & 511u])
                                : d.vramWriteGen;

    // Fast path 1: Full-CLUT overwrite (T8/T8H + CT32/CT24 + CSM1 + CSA=0).
    if (!fourBit && thirtyTwoBit && tex0.csm == 0u && tex0.csa == 0u)
    {
        if (d.lastFullClutValid &&
            d.lastFullClutCbp == tex0.cbp &&
            d.lastFullClutCpsm == tex0.cpsm &&
            d.lastFullClutGen == srcGen)
            return;

        auto &entry = d.clutFullCache[tex0.cbp & 511u];
        if (!entry.valid || entry.cbp != tex0.cbp || entry.cpsm != tex0.cpsm || entry.gen != srcGen)
        {
            d.store.DecodeCsm1Full32(tex0.cbp, tex0.cpsm, entry.clut);
            entry.hash = GSTextureStore::HashClut(entry.clut);
            entry.cbp = tex0.cbp;
            entry.cpsm = tex0.cpsm;
            entry.gen = srcGen;
            entry.valid = true;
        }
        if (d.clutHash != entry.hash ||
            std::memcmp(d.store.ClutData().data(), entry.clut.data(), sizeof(entry.clut)) != 0)
        {
            flushPendingIfIndexed();
            d.store.SetClutData(entry.clut);
            d.clutHash = entry.hash;
            d.lastPartialClutValid = false;
        }
        d.lastFullClutValid = true;
        d.lastFullClutCbp = tex0.cbp;
        d.lastFullClutCpsm = tex0.cpsm;
        d.lastFullClutGen = srcGen;
        return;
    }

    // Fast path 2: Repeat partial CLUT (T4, CT16/CT16S, CSA!=0, or CSM2) unchanged since last load.
    if (d.lastPartialClutValid &&
        d.lastPartialClutCbp == tex0.cbp &&
        d.lastPartialClutCpsm == tex0.cpsm &&
        d.lastPartialClutCsm == tex0.csm &&
        d.lastPartialClutCsa == tex0.csa &&
        d.lastPartialClutFourBit == fourBit &&
        d.lastPartialClutGen == srcGen &&
        (tex0.csm == 0u ||
         (d.lastPartialClutTexclut.cbw == texclut.cbw &&
          d.lastPartialClutTexclut.cou == texclut.cou &&
          d.lastPartialClutTexclut.cov == texclut.cov)))
        return;

    // Fast path 3: Cached CSM1 partial CLUT (T4 16-color, CT16/CT16S, or CSA!=0).
    if (tex0.csm == 0u)
    {
        const uint32_t entryCount = fourBit ? 16u : 256u;
        const bool loadCsm1Suffix = thirtyTwoBit && !fourBit;
        const uint32_t destinationBase = (static_cast<uint32_t>(tex0.csa) & (thirtyTwoBit ? 0x0Fu : 0x1Fu)) << 4u;
        const uint32_t first = loadCsm1Suffix ? destinationBase : 0u;
        const uint32_t count = entryCount - first;
        const uint32_t slot = (tex0.cbp ^ (static_cast<uint32_t>(tex0.csa) << 4u) ^ (fourBit ? 256u : 0u)) & 511u;
        auto &entry = d.clutPartialCache[slot];
        if (!entry.valid || entry.cbp != tex0.cbp || entry.cpsm != tex0.cpsm ||
            entry.csa != tex0.csa || entry.fourBit != fourBit || entry.gen != srcGen)
        {
            d.store.DecodeCsm1Words(tex0, first, count, entry.words.data());
            entry.cbp = tex0.cbp;
            entry.cpsm = tex0.cpsm;
            entry.csa = tex0.csa;
            entry.fourBit = fourBit;
            entry.gen = srcGen;
            entry.first = first;
            entry.count = count;
            entry.valid = true;
        }
        if (d.store.ClutWordsDiffer(tex0, entry.first, entry.words.data(), entry.count))
        {
            flushPendingIfIndexed();
            d.store.ApplyClutWords(tex0, entry.first, entry.words.data(), entry.count);
            d.clutHash = d.store.ClutHash();
            d.lastFullClutValid = false;
        }
        d.lastPartialClutValid = true;
        d.lastPartialClutCbp = tex0.cbp;
        d.lastPartialClutCpsm = tex0.cpsm;
        d.lastPartialClutCsm = tex0.csm;
        d.lastPartialClutCsa = tex0.csa;
        d.lastPartialClutFourBit = fourBit;
        d.lastPartialClutTexclut = texclut;
        d.lastPartialClutGen = srcGen;
        return;
    }

    // CSM2 fallback (rare).
    flushPendingIfIndexed();
    GSTex0Reg forceTex0 = tex0;
    forceTex0.cld = 1u;
    d.store.LoadClut(forceTex0, texclut);
    d.clutHash = d.store.ClutHash();
    d.lastFullClutValid = false;
    d.lastPartialClutValid = true;
    d.lastPartialClutCbp = tex0.cbp;
    d.lastPartialClutCpsm = tex0.cpsm;
    d.lastPartialClutCsm = tex0.csm;
    d.lastPartialClutCsa = tex0.csa;
    d.lastPartialClutFourBit = fourBit;
    d.lastPartialClutTexclut = texclut;
    d.lastPartialClutGen = srcGen;
}

void GSHwBackend::BeginTransfer(const GSTransferCommand &command)
{
    GsProfScope upProf(g_profGsUploadUs);
    Impl &d = *m_impl;
    d.flushPending();
    d.noteTransfer(command);
    if (command.direction == 0u)
    {
        const uint32_t rows = static_cast<uint32_t>(command.trxpos.dsay) + command.trxreg.rrh;
        const uint32_t lo = command.bitbltbuf.dbp;
        const uint32_t hi = lo + spanBlocks(command.bitbltbuf.dpsm, command.bitbltbuf.dbw, rows, lo);
        uint32_t bits = 0u;
        switch (command.bitbltbuf.dpsm)
        {
        case GS_PSM_CT32: case GS_PSM_Z32: bits = 32u; break;
        case GS_PSM_CT24: case GS_PSM_Z24: bits = 24u; break;
        case GS_PSM_CT16: case GS_PSM_CT16S: case GS_PSM_Z16: case GS_PSM_Z16S: bits = 16u; break;
        case GS_PSM_T8: case GS_PSM_T8H: bits = 8u; break;
        case GS_PSM_T4: case GS_PSM_T4HL: case GS_PSM_T4HH: bits = 4u; break;
        default: bits = 0u; break;
        }
        const uint64_t totalPx = static_cast<uint64_t>(command.trxreg.rrw) * command.trxreg.rrh;
        const uint64_t expBytes = (bits != 0u && totalPx != 0u) ? ((totalPx * bits) / 8u) : 0u;
        d.pendingHostXfer.active = true;
        d.pendingHostXfer.invalidated = false;
        d.pendingHostXfer.cmd = command;
        d.pendingHostXfer.lo = lo;
        d.pendingHostXfer.hi = hi;
        d.pendingHostXfer.expectedBytes = (expBytes > 0u && expBytes <= 0x1000000u && ((totalPx * bits) & 7u) == 0u)
                                              ? static_cast<uint32_t>(expBytes) : 0u;
        static const long xferWatch = std::getenv("GOW_GS_HW_XFERWATCH") ? std::strtol(std::getenv("GOW_GS_HW_XFERWATCH"), nullptr, 16) : -1;
        if (xferWatch >= 0 && lo <= static_cast<uint32_t>(xferWatch) && static_cast<uint32_t>(xferWatch) < hi)
            d.xferWatchHit = true, std::fprintf(stderr, "[gs-hw-xfer] dir=%u dbp=%x dbw=%u dpsm=%u dsa=%u,%u rr=%ux%u\n", command.direction,
                         command.bitbltbuf.dbp, command.bitbltbuf.dbw, command.bitbltbuf.dpsm, command.trxpos.dsax,
                         command.trxpos.dsay, command.trxreg.rrw, command.trxreg.rrh);
        return;
    }
    d.pendingHostXfer.active = false;
    d.store.BeginTransfer(command);
    if (command.direction == 2u)
    {
        const uint32_t rows = static_cast<uint32_t>(command.trxpos.dsay) + command.trxreg.rrh;
        const uint32_t lo = command.bitbltbuf.dbp, hi = lo + spanBlocks(command.bitbltbuf.dpsm, command.bitbltbuf.dbw, rows, lo);
        d.invalidateHostUploads(lo, hi);
        d.invalidateBlocks(lo, hi);
        d.markBlocksUploaded(lo, hi, true);
    }
}

void GSHwBackend::UploadImage(const uint8_t *data, uint32_t sizeBytes)
{
    GsProfScope upProf(g_profGsUploadUs);
    Impl &d = *m_impl;
    if (d.xferWatchHit && sizeBytes >= 32u)
    {
        std::fprintf(stderr, "[gs-hw-xfer] data %u bytes:", sizeBytes);
        for (uint32_t i = 0; i < 32u; ++i)
            std::fprintf(stderr, " %02x", data[i]);
        std::fprintf(stderr, "\n");
    }
    const bool watched = d.xferWatchHit;
    d.xferWatchHit = false;
    if (d.pendingHostXfer.active && !d.pendingHostXfer.invalidated)
    {
        const auto &cmd = d.pendingHostXfer.cmd;
        const uint32_t lo = d.pendingHostXfer.lo, hi = d.pendingHostXfer.hi;
        if (data && sizeBytes > 0u && d.pendingHostXfer.expectedBytes != 0u && sizeBytes == d.pendingHostXfer.expectedBytes)
        {
            const uint64_t h = fastHash64(data, sizeBytes);
            auto itPrev = d.lastHostUploads.find(cmd.bitbltbuf.dbp);
            if (itPrev != d.lastHostUploads.end() &&
                itPrev->second.dbw == cmd.bitbltbuf.dbw &&
                itPrev->second.dpsm == cmd.bitbltbuf.dpsm &&
                itPrev->second.dsax == cmd.trxpos.dsax &&
                itPrev->second.dsay == cmd.trxpos.dsay &&
                itPrev->second.rrw == cmd.trxreg.rrw &&
                itPrev->second.rrh == cmd.trxreg.rrh &&
                itPrev->second.sizeBytes == sizeBytes &&
                itPrev->second.hash == h)
            {
                ++d.stats.xferSkips;
                d.pendingHostXfer.active = false;
                d.markBlocksUploaded(lo, hi, false);
                return;
            }
            d.invalidateHostUploads(lo, hi);
            d.invalidateBlocks(lo, hi);
            const uint32_t dbwEff = std::max<uint32_t>(cmd.bitbltbuf.dbw, 1u);
            const bool contiguousCt32 = d.vram != nullptr &&
                                        cmd.bitbltbuf.dpsm == GS_PSM_CT32 &&
                                        (cmd.bitbltbuf.dbp & 31u) == 0u &&
                                        cmd.trxpos.dsax == 0u && cmd.trxpos.dsay == 0u &&
                                        cmd.trxreg.rrw == dbwEff * 64u &&
                                        (cmd.trxreg.rrh & 31u) == 0u &&
                                        sizeBytes <= 262144u &&
                                        static_cast<uint64_t>(cmd.bitbltbuf.dbp) * 256u + sizeBytes <= d.vramSize;
            const uint64_t swKey = h ^ ((static_cast<uint64_t>(dbwEff) | (static_cast<uint64_t>(cmd.trxreg.rrh) << 16)) * 0x9E3779B97F4A7C15ull);
            bool usedMemcpy = false;
            if (contiguousCt32)
            {
                auto swIt = d.swizzledPageCache.find(swKey);
                if (swIt != d.swizzledPageCache.end() && swIt->second.bytes.size() == sizeBytes)
                {
                    swIt->second.lastUse = ++d.useCounter;
                    std::memcpy(d.vram + static_cast<size_t>(cmd.bitbltbuf.dbp) * 256u, swIt->second.bytes.data(), sizeBytes);
                    ++d.stats.xferMemcpy;
                    usedMemcpy = true;
                }
            }
            if (!usedMemcpy)
            {
                d.store.BeginTransfer(cmd);
                d.store.Upload(data, sizeBytes);
                if (contiguousCt32)
                {
                    if (d.swizzledPageCache.size() >= 64u)
                    {
                        auto oldest = d.swizzledPageCache.begin();
                        for (auto it = d.swizzledPageCache.begin(); it != d.swizzledPageCache.end(); ++it)
                            if (it->second.lastUse < oldest->second.lastUse)
                                oldest = it;
                        d.swizzledPageCache.erase(oldest);
                    }
                    Impl::SwizzledPageEntry entry;
                    entry.bytes.resize(sizeBytes);
                    std::memcpy(entry.bytes.data(), d.vram + static_cast<size_t>(cmd.bitbltbuf.dbp) * 256u, sizeBytes);
                    entry.lastUse = ++d.useCounter;
                    d.swizzledPageCache[swKey] = std::move(entry);
                }
            }
            if (d.lastHostUploads.size() > 256u)
                d.lastHostUploads.clear();
            d.lastHostUploads[cmd.bitbltbuf.dbp] = {
                cmd.bitbltbuf.dbp, cmd.bitbltbuf.dbw, cmd.bitbltbuf.dpsm,
                cmd.trxpos.dsax, cmd.trxpos.dsay, cmd.trxreg.rrw, cmd.trxreg.rrh,
                lo, hi, sizeBytes, h};
            d.pendingHostXfer.invalidated = true;
            d.pendingHostXfer.active = false;
            d.markBlocksUploaded(lo, hi, true);
            if (watched && d.vram)
            {
                static const long block = std::strtol(std::getenv("GOW_GS_HW_XFERWATCH"), nullptr, 16);
                uint32_t ph = 2166136261u;
                for (uint32_t i = 0; i < 8192u; ++i)
                    ph = (ph ^ d.vram[static_cast<size_t>(block) * 256u + i]) * 16777619u;
                std::fprintf(stderr, "[gs-hw-xfer] page hash after upload %08x\n", ph);
            }
            return;
        }
        d.store.BeginTransfer(cmd);
        d.invalidateHostUploads(lo, hi);
        d.invalidateBlocks(lo, hi);
        d.pendingHostXfer.invalidated = true;
        d.markBlocksUploaded(lo, hi, true);
    }
    else if (d.pendingHostXfer.active && d.pendingHostXfer.invalidated)
    {
        d.markBlocksUploaded(d.pendingHostXfer.lo, d.pendingHostXfer.hi, true);
    }
    d.store.Upload(data, sizeBytes);
    if (watched && d.vram)
    {
        static const long block = std::strtol(std::getenv("GOW_GS_HW_XFERWATCH"), nullptr, 16);
        uint32_t h = 2166136261u;
        for (uint32_t i = 0; i < 8192u; ++i)
            h = (h ^ d.vram[static_cast<size_t>(block) * 256u + i]) * 16777619u;
        std::fprintf(stderr, "[gs-hw-xfer] page hash after upload %08x\n", h);
    }
}

void GSHwBackend::Flush()
{
    m_impl->flushPending();
}

void GSHwBackend::TextureFlush()
{
    m_impl->flushPending(); // textures are re-read from the store when an upload overlaps them, not on TEXFLUSH
}

void GSHwBackend::Sync(GSSyncReason)
{
    m_impl->flushPending();
}

bool GSHwBackend::ClearFramebuffer(const GSContext &context, uint32_t rgba)
{
    Impl &d = *m_impl;
    if (!d.ensure() || context.frame.fbw == 0u)
        return false;
    d.flushPending();
    const Api &g = d.gl();
    RenderTarget &rt = d.target(context.frame.fbp, context.frame.fbw);
    rt.has3dDepth = false;
    rt.ssaoApplied = false;
    rt.hdrBloomApplied = false;
    d.bindFbo(rt.fbo);
    d.setScissorTest(true);
    const int sx0 = context.scissor.x0, sy0 = context.scissor.y0;
    d.setScissorRect(static_cast<GLint>(std::floor(sx0 * d.scale)), static_cast<GLint>(std::floor(sy0 * d.scale)),
                     static_cast<GLsizei>(std::ceil((context.scissor.x1 - sx0 + 1) * d.scale)),
                     static_cast<GLsizei>(std::ceil((context.scissor.y1 - sy0 + 1) * d.scale)));
    d.setColorMask(true, true, true, true);
    g.ClearColor((rgba & 0xFF) / 255.0f, ((rgba >> 8) & 0xFF) / 255.0f, ((rgba >> 16) & 0xFF) / 255.0f, ((rgba >> 24) & 0xFF) / 255.0f);
    g.Clear(kColorBufferBit);
    d.setScissorTest(false);
    return true;
}

// GOW-Port: the game never reads GS memory back (LOCAL->HOST), so there is nothing to hand out.
uint32_t GSHwBackend::ConsumeLocalToHostBytes(uint8_t *, uint32_t)
{
    return 0u;
}

uint32_t GSHwBackend::ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
{
    return m_impl->store.Read(psm, base, bw, x, y);
}

void GSHwBackend::WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
{
    m_impl->lastHostUploads.clear();
    m_impl->store.Write(psm, base, bw, x, y, value);
    ++m_impl->vramWriteGen;
    m_impl->pageWriteGen.fill(m_impl->vramWriteGen);
    m_impl->lastFullClutValid = false;
    m_impl->lastPartialClutValid = false;
}

void GSHwBackend::SnapshotVram(std::vector<uint8_t> &out) const
{
    m_impl->store.Snapshot(out);
}

GSTransferSnapshot GSHwBackend::GetTransferSnapshot() const
{
    return m_impl->store.TransferState();
}

PresentationFrame GSHwBackend::Present(const GSPresentationRequest &request)
{
    Impl &d = *m_impl;
    PresentationFrame frame;
    if (!d.ensure())
        return frame;
    d.flushPending();
    basara::text_bridge::noteGsPresent(d.frameSawTextMarkers);
    d.frameSawTextMarkers = false;
    d.syncTexReplacements();
    ++d.presentCount;
    if ((d.presentCount & 15) == 0 &&
        (d.replacements.hasReplacementFiles() || basara::settings::dumpTextures() || !d.replacementGlCache.empty()))
    {
        d.replacements.publishStatus(static_cast<uint32_t>(d.replacementGlCache.size()), d.replTextureBytes);
    }
    d.dumpAfterSkip = false;
    d.frameBatch = 0;
    d.replUploadsThisFrame = 0;
    d.replUploadBytesThisFrame = 0;
    d.reportStats();
    const bool enable1 = (request.pmode & 1ull) != 0ull, enable2 = (request.pmode & 2ull) != 0ull;
    const auto decode = [&](bool enabled, uint64_t dispfb, uint64_t display, uint32_t &fbp, uint32_t &fbw, uint32_t &dbx, uint32_t &dby,
                            uint32_t &w, uint32_t &h)
    {
        fbp = static_cast<uint32_t>(dispfb & 0x1FFu);
        fbw = std::max<uint32_t>(1u, static_cast<uint32_t>((dispfb >> 9) & 0x3Fu));
        dbx = static_cast<uint32_t>((dispfb >> 32) & 0x7FFu);
        dby = static_cast<uint32_t>((dispfb >> 43) & 0x7FFu);
        const uint32_t hdiv = static_cast<uint32_t>((display >> 23) & 0xFu) + 1u;
        const uint32_t vdiv = static_cast<uint32_t>((display >> 27) & 0x3u) + 1u;
        w = (static_cast<uint32_t>((display >> 32) & 0xFFFu) + 1u) / hdiv;
        h = (static_cast<uint32_t>((display >> 44) & 0x7FFu) + 1u) / vdiv;
        return enabled && display != 0u && w != 0u && h != 0u;
    };
    // GOW_GS_HW_DISPLOG=1: the display registers each time they change (picture size and placement per mode)
    static const bool dispLog = std::getenv("GOW_GS_HW_DISPLOG") != nullptr;
    static uint64_t lastDisp[6] = {};
    if (dispLog && (request.pmode != lastDisp[0] || request.dispfb1 != lastDisp[1] || request.display1 != lastDisp[2] ||
                    request.dispfb2 != lastDisp[3] || request.display2 != lastDisp[4] || request.smode2 != lastDisp[5]))
    {
        lastDisp[0] = request.pmode; lastDisp[1] = request.dispfb1; lastDisp[2] = request.display1;
        lastDisp[3] = request.dispfb2; lastDisp[4] = request.display2; lastDisp[5] = request.smode2;
        std::fprintf(stderr, "[gs-hw-disp] present=%d pmode=%llx smode2=%llx dispfb1=%llx display1=%llx dispfb2=%llx display2=%llx\n",
                     d.presentCount, (unsigned long long)request.pmode, (unsigned long long)request.smode2, (unsigned long long)request.dispfb1,
                     (unsigned long long)request.display1, (unsigned long long)request.dispfb2, (unsigned long long)request.display2);
    }
    if (d.statsEnabled)
    {
        static int shown = 0;
        if (shown++ < 6)
            std::fprintf(stderr, "[gs-hw] present pmode=%llx smode2=%llx dispfb1=%llx display1=%llx dispfb2=%llx display2=%llx\n",
                         (unsigned long long)request.pmode, (unsigned long long)request.smode2, (unsigned long long)request.dispfb1,
                         (unsigned long long)request.display1, (unsigned long long)request.dispfb2, (unsigned long long)request.display2);
    }
    // the two read circuits; circuit 1 is shown over circuit 2 (or BGCOLOR), blended by ALP (MMOD) or its own alpha x2
    uint32_t fbp1, fbw1, dbx1, dby1, w1, h1, fbp2, fbw2, dbx2, dby2, w2, h2;
    const bool ok1 = enable1 && decode(true, request.dispfb1, request.display1, fbp1, fbw1, dbx1, dby1, w1, h1);
    const bool ok2 = enable2 && decode(true, request.dispfb2, request.display2, fbp2, fbw2, dbx2, dby2, w2, h2);
    static const bool s_snapEveryEnabled = []()
    {
        const char *env = std::getenv("BASARA_SNAP_EVERY");
        return env != nullptr && *env != '\0' && std::strtoul(env, nullptr, 10) > 0u;
    }();
    const bool shared = d.context.Shared() && GSSharedPresent::Active() && !s_snapEveryEnabled;
    if (!ok1 && !ok2)
    {
        if (shared)
            GSGL::PublishSharedTexture(d.gl(), 0u, 0u, 0u, d.presentCount, 0u, 0u, request.vsyncTick);
        return frame;
    }
    // The host window shows the TV area of the game's own picture: 448 lines from DY 50 (gameplay, menus). The movies set
    // a 480-line display at the same DY; their streams are 640x480 with the picture in the top 448 lines and 32 black
    // lines below, which a TV shows in its bottom border. Taller displays are cut to 448 lines, so a movie fills the
    // window like the game does instead of leaving a black band under it.
    constexpr uint32_t kTvLines = 448u;
    const uint32_t fbp = ok1 ? fbp1 : fbp2, w = ok1 ? w1 : w2, h = std::min(ok1 ? h1 : h2, kTvLines);
    d.lastPresentDisplayW = w;
    d.lastPresentedFieldH = (h > 260u) ? 448u : 224u;
    frame.displayFbp = fbp;
    frame.sourceFbp = fbp;
    // GOW_GS_HW_DISPDUMP=<n>: the n-th present after the displayed buffer's size changed (e.g. a movie starts) writes that
    // whole render target to gs_hw_disp_<fbp>_<w>x<h>.ppm (what the read circuit can reach, beyond the displayed area)
    static const int dispDumpAt = std::getenv("GOW_GS_HW_DISPDUMP") ? std::atoi(std::getenv("GOW_GS_HW_DISPDUMP")) : -1;
    static uint32_t dispDumpSize = 0;
    static int dispDumpCount = 0;
    if (dispDumpAt >= 0)
    {
        if ((w << 16 | h) != dispDumpSize)
            dispDumpSize = w << 16 | h, dispDumpCount = 0;
        if (dispDumpCount++ == dispDumpAt)
            if (RenderTarget *rt = d.findTarget(fbp))
            {
                std::vector<uint8_t> px(static_cast<size_t>(rt->glW) * rt->glH * 4u);
                d.gl().BindFramebuffer(kFramebuffer, rt->fbo);
                d.gl().PixelStorei(kPackAlignment, 1);
                d.gl().ReadPixels(0, 0, rt->glW, rt->glH, kRgba, kUnsignedByte, px.data());
                char name[64];
                std::snprintf(name, sizeof(name), "gs_hw_disp_%u_%ux%u.ppm", fbp, w, h);
                if (FILE *f = std::fopen(name, "wb"))
                {
                    std::fprintf(f, "P6 %u %u 255 ", rt->glW, rt->glH);
                    for (size_t i = 0; i + 3 < px.size(); i += 4)
                        std::fwrite(&px[i], 1, 3, f);
                    std::fclose(f);
                }
            }
    }
    float effPresentScale = std::min(d.scale, static_cast<float>(d.maxTexSize) / static_cast<float>(std::max<uint32_t>(1u, std::max(w, h))));
    if (shared && d.scale > 4.01f && w > 0u)
    {
#ifdef _WIN32
        static const uint32_t kHostMaxW = []() -> uint32_t {
            const int sw = GetSystemMetrics(0 /* SM_CXSCREEN */);
            return static_cast<uint32_t>(std::clamp(sw > 0 ? sw : 1920, 1920, 3840));
        }();
#else
        constexpr uint32_t kHostMaxW = 2560u;
#endif
        const uint32_t maxPresW = std::max<uint32_t>(2048u, kHostMaxW);
        if (static_cast<float>(w) * effPresentScale > static_cast<float>(maxPresW))
            effPresentScale = std::max(4.0f, static_cast<float>(maxPresW) / static_cast<float>(w));
    }
    const uint32_t outW = static_cast<uint32_t>(std::ceil(w * effPresentScale));
    const uint32_t outH = static_cast<uint32_t>(std::ceil(h * effPresentScale));
    frame.width = outW;
    frame.height = outH;
    if (!shared)
        frame.pixels.assign(static_cast<size_t>(outW) * outH * 4u, 0u);
    const Api &g = d.gl();
    g.PixelStorei(kPackAlignment, 1);
    static const int depthDumpAt = std::getenv("GOW_GS_HW_DEPTHDUMP") ? std::atoi(std::getenv("GOW_GS_HW_DEPTHDUMP")) : -1;
    if (depthDumpAt >= 0 && d.presentCount == depthDumpAt)
    {
        RenderTarget *main = d.findTarget(0);
        if (main && main->depth)
        {
            std::vector<float> depth(static_cast<size_t>(main->glW) * main->glH);
            g.BindFramebuffer(kFramebuffer, main->fbo);
            g.ReadPixels(0, 0, main->glW, main->glH, kDepthComponent, kFloat, depth.data());
            if (FILE *f = std::fopen("gs_hw_depth.pgm", "wb"))
            {
                std::fprintf(f, "P5 %u %u 255 ", main->glW, main->glH);
                for (float v : depth)
                {
                    const uint8_t b = static_cast<uint8_t>(std::min(255.0f, std::max(0.0f, v * 255.0f)));
                    std::fwrite(&b, 1, 1, f);
                }
                std::fclose(f);
            }
        }
    }

    // GOW_GS_HW_EDGELOG=1: every 300 presents, the displayed buffer's first host rows (at x = width/2) and columns
    // (at y = height/2) before composition (edge artefacts: what the frame buffer holds there)
    static const bool edgeLog = std::getenv("GOW_GS_HW_EDGELOG") != nullptr;
    if (edgeLog && d.presentCount % 300 == 0)
        if (RenderTarget *rt = d.findTarget(fbp))
        {
            uint8_t px[4 * 8];
            g.BindFramebuffer(kFramebuffer, rt->fbo);
            std::fprintf(stderr, "[gs-hw-edge] fbp=%x gl=%ux%u rows:", fbp, rt->glW, rt->glH);
            for (uint32_t y = 0; y < 8; ++y)
            {
                g.ReadPixels(static_cast<GLint>(rt->glW / 2u), static_cast<GLint>(y), 1, 1, kRgba, kUnsignedByte, px);
                std::fprintf(stderr, " %02x%02x%02x", px[0], px[1], px[2]);
            }
            std::fprintf(stderr, " cols:");
            for (uint32_t x = 0; x < 8; ++x)
            {
                g.ReadPixels(static_cast<GLint>(x), static_cast<GLint>(rt->glH / 4u), 1, 1, kRgba, kUnsignedByte, px);
                std::fprintf(stderr, " %02x%02x%02x", px[0], px[1], px[2]);
            }
            std::fprintf(stderr, " usedW=%u pxW=%u\n", rt->usedW, rt->pxW);
        }

    // compose the read circuits on the GPU, then read the result back once
    if (!d.presentProgram)
        return frame;
    if (RenderTarget *prt = d.displayTarget(fbp); prt && prt->has3dDepth)
    {
        if (basara::settings::ssao() > 0 && !prt->ssaoApplied)
            d.applySsaoIfNeeded(*prt);
        if (Impl::anyHdrOrLevelAFxEnabled() && !prt->hdrBloomApplied)
            d.applyHdrPostIfNeeded(*prt);
    }
    if (!d.presentFbo || d.presentW != outW || d.presentH != outH)
    {
        if (d.presentTex)
        {
            d.forgetTexture(d.presentTex);
            g.DeleteTextures(1, &d.presentTex);
        }
        if (!d.presentFbo)
            g.GenFramebuffers(1, &d.presentFbo);
        g.GenTextures(1, &d.presentTex);
        d.forgetTexture(d.presentTex);
        g.BindTexture(kTexture2D, d.presentTex);
        g.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRgba8), outW, outH, 0, kRgba, kUnsignedByte, nullptr);
        // complete without mipmaps (glCopyImageSubData refuses incomplete textures)
        g.TexParameteri(kTexture2D, kTextureMinFilter, kLinear);
        g.TexParameteri(kTexture2D, kTextureMagFilter, kLinear);
        g.BindFramebuffer(kFramebuffer, d.presentFbo);
        g.FramebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, d.presentTex, 0);
        d.presentW = outW;
        d.presentH = outH;
        d.invalidateGlState();
    }
        d.bindFbo(d.presentFbo);
        d.setViewport(outW, outH);
        d.setScissorTest(false);
        d.setDepthTest(false);
        d.setColorMask(true, true, true, true);
        g.ClearColor(0.f, 0.f, 0.f, 1.f);
        g.Clear(kColorBufferBit);
        d.useProgram(d.presentProgram);
        d.bindVao(d.presentVao);
        d.bindTex2D(0u, 0u);
        g.Uniform1i(d.locPresentSrc, 0);
    // GOW2 cleared row 0 with a line primitive (enable via GOW_GS_HW_EDGE_CLAMP=1); Basara 2 renders valid pixels at row/col 0.
    static const bool edgeClamp = std::getenv("GOW_GS_HW_EDGE_CLAMP") != nullptr && std::getenv("GOW_GS_HW_EDGE_CLAMP")[0] != '0';
    g.Uniform1i(d.locPresentEdge, edgeClamp ? static_cast<GLint>(std::lround(2.0f * d.scale)) : 0);
    g.Uniform1f(d.locPresentCas, basara::settings::casSharpen());
    g.Uniform1i(d.locPresentFxaa, basara::settings::fxaa() ? 1 : 0);
    g.Uniform1i(d.locPresentShadeBoost, basara::settings::shadeBoost() ? 1 : 0);
    g.Uniform4f(d.locPresentShadeParams,
                static_cast<float>(basara::settings::brightness()) / 50.0f,
                static_cast<float>(basara::settings::contrast()) / 50.0f,
                static_cast<float>(basara::settings::saturation()) / 50.0f,
                static_cast<float>(basara::settings::gamma()) / 50.0f);
    g.Uniform1i(d.locPresentPostPreset, basara::settings::postPreset());
    g.Uniform1i(d.locPresentFilter, basara::settings::presentFilter());
    const bool mmod = ((request.pmode >> 5) & 1u) != 0u, slbg = ((request.pmode >> 7) & 1u) != 0u;
    const uint32_t alp = static_cast<uint32_t>((request.pmode >> 8) & 0xFFu);
    // Field-mode (smode2 & 3 == 3) interlaced de-bobbing: games alternate two frame buffers where the odd field
    // offsets XYOFFSET.OFY by +8 subpixels (+0.5 GS px) to cancel CRT half-line interlace; compensate on host output.
    static const bool noDebob = []()
    {
        const char *v = std::getenv("BASARA_NO_DEBOB");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    const bool interlacedField = ((request.smode2 & 3u) == 3u) && !noDebob;
    struct FieldPairState
    {
        uint32_t fbp[2] = {~0u, ~0u};
        uint8_t ofyMod16[2] = {0u, 0u};
        uint8_t nextSlot = 0u;
    };
    static FieldPairState s_fieldPairs[2]{};
    const auto computeFieldDebobPx = [&](int circuit, uint32_t cfbp, const RenderTarget &rt) -> float
    {
        if (!interlacedField)
        {
            s_fieldPairs[circuit] = {};
            return 0.0f;
        }
        FieldPairState &fp = s_fieldPairs[circuit];
        if (fp.fbp[0] == cfbp)
            fp.ofyMod16[0] = rt.lastOfyMod16;
        else if (fp.fbp[1] == cfbp)
            fp.ofyMod16[1] = rt.lastOfyMod16;
        else
        {
            fp.fbp[fp.nextSlot] = cfbp;
            fp.ofyMod16[fp.nextSlot] = rt.lastOfyMod16;
            fp.nextSlot ^= 1u;
        }
        if (fp.fbp[0] == ~0u || fp.fbp[1] == ~0u)
            return 0.0f;
        const uint8_t minOfy = std::min(fp.ofyMod16[0], fp.ofyMod16[1]);
        if (rt.lastOfyMod16 <= minOfy)
            return 0.0f;
        const float gsShift = static_cast<float>(rt.lastOfyMod16 - minOfy) / 16.0f;
        return gsShift * rt.targetScale;
    };
    const auto drawCircuit = [&](int circuit, uint32_t cfbp, uint64_t dispfb, uint32_t cdbx, uint32_t cdby, bool alphaFactor)
    {
        RenderTarget *rt = d.displayTarget(cfbp);
        if (!rt)
            return;
        const float debobYFloat = computeFieldDebobPx(circuit, cfbp, *rt);
        const GLint debobYInt = static_cast<GLint>(std::floor(debobYFloat + 1e-4f));
        const float debobYFrac = debobYFloat - static_cast<float>(debobYInt);
        const float rtScale = rt->targetScale;
        const float srcRatio = rtScale / std::max(effPresentScale, 0.001f);
        d.bindTex2D(0u, rt->color);
        const bool isExact = (std::fabs(srcRatio - 1.0f) < 0.01f) && (std::fabs(debobYFrac) < 1e-4f);
        d.applyTexFilterById(rt->color, isExact ? kNearest : kLinear, isExact ? kNearest : kLinear);
        g.Uniform2f(d.locPresentScale, srcRatio, srcRatio);
        g.Uniform4i(d.locPresentOffset, static_cast<GLint>(cdbx * rtScale), static_cast<GLint>(cdby * rtScale) - debobYInt,
                    ((dispfb >> 15) & 0x1Fu) == GS_PSM_CT24 ? 1 : 0, alphaFactor ? 1 : 0);
        if (d.locPresentSubpixY >= 0)
            g.Uniform1f(d.locPresentSubpixY, -debobYFrac);
        g.DrawArrays(kTriangles, 0, 3);
        d.applyTexFilterById(rt->color, kLinear, kLinear);
    };
    d.setBlendOff();
    if (ok1 && ok2)
    {
        if (slbg)
        {
            g.ClearColor(static_cast<float>(request.bgcolor & 0xFFu) / 255.f, static_cast<float>((request.bgcolor >> 8) & 0xFFu) / 255.f,
                         static_cast<float>((request.bgcolor >> 16) & 0xFFu) / 255.f, 1.f);
            g.Clear(kColorBufferBit);
        }
        else
            drawCircuit(1, fbp2, request.dispfb2, dbx2, dby2, false);
        const GLenum sf = mmod ? kConstantColor : 0x0302 /*SRC_ALPHA*/;
        const GLenum df = mmod ? kOneMinusConstantColor : 0x0303 /*ONE_MINUS_SRC_ALPHA*/;
        if (mmod)
        {
            const float f = static_cast<float>(alp) / 255.f;
            g.BlendColor(f, f, f, f);
        }
        d.setBlendFuncEq(kFuncAdd, kFuncAdd, sf, df, kZero, kOne);
        drawCircuit(0, fbp1, request.dispfb1, dbx1, dby1, true);
        d.setBlendOff();
    }
    else
        drawCircuit(ok1 ? 0 : 1, fbp, ok1 ? request.dispfb1 : request.dispfb2, ok1 ? dbx1 : dbx2, ok1 ? dby1 : dby2, false);
    d.presentSeqs[d.presentSeqIndex] = d.writeSeq;
    d.presentSeqIndex = (d.presentSeqIndex + 1u) % static_cast<unsigned>(d.presentSeqs.size());
    if (d.presentCount % 300 == 0 && d.staleDisplaySubstitutions)
    {
        std::fprintf(stderr, "[gs-hw-display] %llu of the last 300 presents showed fbp=%u for stale displayed fbp=%u\n",
                     (unsigned long long)d.staleDisplaySubstitutions, d.staleDisplaySource, d.staleDisplayFbp);
        d.staleDisplaySubstitutions = 0;
    }
    d.bindVao(d.vao);
    // the displayed image is opaque: force alpha to 1 on the GPU (the host draws it with blending)
    d.setColorMask(false, false, false, true);
    g.ClearColor(0.f, 0.f, 0.f, 1.f);
    g.Clear(kColorBufferBit);
    d.setColorMask(true, true, true, true);
    if (basara::remaster::r5ReplayBuffer() && basara::replay::shouldCapturePresentFrame())
    {
        std::vector<uint8_t> capPx(static_cast<size_t>(outW) * outH * 4u);
        g.ReadPixels(0, 0, outW, outH, kRgba, kUnsignedByte, capPx.data());
        basara::replay::captureFrameRgb(capPx.data(), static_cast<int>(outW), static_cast<int>(outH));
    }
    if (shared)
    {
        d.frameLatency.beforePresent(g);
        // GOW-Port: zero-copy presentation: GPU copy into a texture shared with the host window, no pixels returned.
        GSGL::PublishSharedTexture(g, d.presentTex, outW, outH, d.presentCount, fbp, fbp, request.vsyncTick);
        d.frameLatency.afterPresent(g);
        d.invalidateGlState();
    }
    else
    {
        g.ReadPixels(0, 0, outW, outH, kRgba, kUnsignedByte, frame.pixels.data());
        d.invalidateGlState();
        // the frontend packs presentation rows with a fixed 640 pixel stride
        if (frame.width < 640u)
        {
            std::vector<uint8_t> rows(static_cast<size_t>(640u) * frame.height * 4u, 0u);
            for (uint32_t y = 0; y < frame.height; ++y)
                std::memcpy(rows.data() + static_cast<size_t>(y) * 640u * 4u, frame.pixels.data() + static_cast<size_t>(y) * frame.width * 4u,
                            static_cast<size_t>(frame.width) * 4u);
            frame.pixels = std::move(rows);
        }
    }

    const uint64_t cur3dCalls = basara::settings::g_3dMatrixCalls.load(std::memory_order_relaxed);
    if (cur3dCalls != d.prev3dCalls)
    {
        d.prev3dCalls = cur3dCalls;
        d.framesWithout3d = 0u;
        basara::settings::g_active3dScene.store(true, std::memory_order_relaxed);
    }
    else if (++d.framesWithout3d >= 4u)
    {
        basara::settings::g_active3dScene.store(false, std::memory_order_relaxed);
    }

    d.hudFullScreenOverlay = false;
    if (RenderTarget *prt = d.findTarget(fbp))
        prt->has3dDepth = prt->ssaoApplied = prt->hdrBloomApplied = false;
    if (ok2)
    {
        if (RenderTarget *prt2 = d.findTarget(fbp2))
            prt2->has3dDepth = prt2->ssaoApplied = prt2->hdrBloomApplied = false;
    }

    const float targetScale = basara::settings::upscale();
    if (std::fabs(targetScale - d.scale) > 0.01f)
    {
        d.flushPending();
        d.destroyPostFxResources();
        for (RenderTarget &rt : d.targets)
            d.destroy(rt);
        d.targets.clear();
        d.lastHostUploads.clear();
        if (d.shuffleCopyTex)
        {
            d.forgetTexture(d.shuffleCopyTex);
            d.gl().DeleteTextures(1, &d.shuffleCopyTex);
            d.shuffleCopyTex = 0;
            d.shuffleCopyW = 0;
            d.shuffleCopyH = 0;
        }
        d.invertedZ.clear();
        d.texParamById.clear();
        d.invalidateGlState();
        d.scale = targetScale;
        std::fprintf(stderr, "[gs-hw] live upscale changed -> %.2f\n", d.scale);
    }
    return shared ? PresentationFrame{} : frame;
}

const char *basaraGsHwLastOp() noexcept
{
    return g_gsHwLastOp.load(std::memory_order_relaxed);
}
