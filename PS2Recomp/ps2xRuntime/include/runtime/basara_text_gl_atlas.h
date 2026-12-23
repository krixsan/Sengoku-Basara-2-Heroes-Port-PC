#pragma once

#include "runtime/basara_settings.h"
#include "runtime/basara_text_bridge.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef STBTT_STATIC
#define STBTT_STATIC
#endif
#ifndef STB_TRUETYPE_IMPLEMENTATION
#define STB_TRUETYPE_IMPLEMENTATION
#endif
#include "runtime/thirdparty/stb_truetype.h"

namespace basara::gl_text
{
    struct BakedGlyph
    {
        float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
        float xoff = 0.0f, yoff = 0.0f, w = 0.0f, h = 0.0f;
        float xadvance = 0.0f;
    };

    struct SdfFontAtlas
    {
        bool ready = false;
        GSGL::GLuint texId = 0;
        int texW = 1024;
        int texH = 1024;
        float bakePixelH = 42.0f;
        float ascentPx = 32.0f;
        float capHeightPx = 30.0f;
        float sdfRangePx = 5.0f;
        std::unordered_map<uint32_t, BakedGlyph> glyphs;

        const BakedGlyph *findGlyph(uint32_t cp) const noexcept
        {
            auto it = glyphs.find(cp);
            if (it != glyphs.end())
                return &it->second;
            it = glyphs.find('?');
            return (it != glyphs.end()) ? &it->second : nullptr;
        }
    };

    struct TextGlVertex
    {
        float x, y;
        float u, v;
        float r0, g0, b0, gradT;
        float r1, g1, b1, alpha;
    };

    inline std::vector<uint32_t> buildAtlasCodepoints()
    {
        std::vector<uint32_t> cps;
        cps.reserve(480);
        for (uint32_t c = 0x0020u; c <= 0x00FFu; ++c)
            cps.push_back(c);
        for (uint32_t c = 0x0100u; c <= 0x017Fu; ++c)
            cps.push_back(c);
        const uint32_t extra[] = {
            0x2013u, 0x2014u, 0x2018u, 0x2019u, 0x201Cu, 0x201Du,
            0x2022u, 0x2026u, 0x2190u, 0x2191u, 0x2192u, 0x2193u,
            0x25A1u, 0x25B2u, 0x25B3u, 0x25BCu, 0x25C6u, 0x25C7u,
            0x25CBu, 0x25CFu, 0x221Eu, 0x2605u, 0x2606u, 0x266Au
        };
        for (uint32_t c : extra)
            cps.push_back(c);
        return cps;
    }

    inline bool readBinaryFile(const std::filesystem::path &p, std::vector<uint8_t> &out)
    {
        std::ifstream in(p, std::ios::binary | std::ios::ate);
        if (!in.is_open())
            return false;
        const std::streamoff sz = in.tellg();
        if (sz <= 0 || sz > 32 * 1024 * 1024)
            return false;
        out.resize(static_cast<size_t>(sz));
        in.seekg(0, std::ios::beg);
        in.read(reinterpret_cast<char *>(out.data()), sz);
        return static_cast<bool>(in);
    }

    inline bool loadAndBakeAtlas(const std::vector<std::filesystem::path> &candidates,
                                 float bakePx,
                                 const GSGL::Api &g,
                                 SdfFontAtlas &out)
    {
        std::vector<uint8_t> ttf;
        std::error_code ec;
        for (const auto &p : candidates)
        {
            if (std::filesystem::is_regular_file(p, ec) && readBinaryFile(p, ttf))
                break;
        }
        if (ttf.empty())
            return false;

        stbtt_fontinfo font{};
        if (!stbtt_InitFont(&font, ttf.data(), stbtt_GetFontOffsetForIndex(ttf.data(), 0)))
            return false;

        std::vector<uint8_t> symTtf;
        stbtt_fontinfo symFont{};
        bool hasSymFont = false;
        const std::vector<std::filesystem::path> symPaths = {
            std::filesystem::path("C:/Windows/Fonts/seguisym.ttf"),
            std::filesystem::path("C:/Windows/Fonts/segoeui.ttf")
        };
        for (const auto &sp : symPaths)
        {
            if (std::filesystem::is_regular_file(sp, ec) && readBinaryFile(sp, symTtf) &&
                stbtt_InitFont(&symFont, symTtf.data(), stbtt_GetFontOffsetForIndex(symTtf.data(), 0)))
            {
                hasSymFont = true;
                break;
            }
        }
        const float symScale = hasSymFont ? stbtt_ScaleForPixelHeight(&symFont, bakePx) : 1.0f;

        const float scale = stbtt_ScaleForPixelHeight(&font, bakePx);
        int asc = 0, desc = 0, gap = 0;
        stbtt_GetFontVMetrics(&font, &asc, &desc, &gap);
        out.bakePixelH = bakePx;
        out.ascentPx = static_cast<float>(asc) * scale;

        int hx0 = 0, hy0 = 0, hx1 = 0, hy1 = 0;
        if (stbtt_GetCodepointBox(&font, 'H', &hx0, &hy0, &hx1, &hy1) && hy1 > hy0)
            out.capHeightPx = static_cast<float>(hy1 - hy0) * scale;
        else
            out.capHeightPx = bakePx * 0.71f;

        const int pad = 5;
        const unsigned char onedge = 180;
        const float distScale = static_cast<float>(onedge) / static_cast<float>(pad);
        out.sdfRangePx = static_cast<float>(pad);

        const int atlasW = 1024;
        const int atlasH = 1024;
        std::vector<uint8_t> pixels(static_cast<size_t>(atlasW) * atlasH, 0u);

        int penX = 2, penY = 2, rowH = 0;
        const auto cps = buildAtlasCodepoints();
        for (uint32_t cp : cps)
        {
            const stbtt_fontinfo *useFont = &font;
            float useScale = scale;
            int glyphIdx = stbtt_FindGlyphIndex(&font, static_cast<int>(cp));
            if (glyphIdx == 0 && cp != ' ' && hasSymFont)
            {
                const int symIdx = stbtt_FindGlyphIndex(&symFont, static_cast<int>(cp));
                if (symIdx != 0)
                {
                    useFont = &symFont;
                    useScale = symScale;
                    glyphIdx = symIdx;
                }
            }
            if (glyphIdx == 0 && cp != ' ')
                continue;

            int adv = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(useFont, static_cast<int>(cp), &adv, &lsb);
            const float xAdv = static_cast<float>(adv) * useScale;

            int gw = 0, gh = 0, xoff = 0, yoff = 0;
            unsigned char *bmp = (cp == ' ') ? nullptr
                : stbtt_GetCodepointSDF(useFont, useScale, static_cast<int>(cp), pad, onedge, distScale, &gw, &gh, &xoff, &yoff);

            BakedGlyph bg{};
            bg.xadvance = xAdv;
            if (bmp != nullptr && gw > 0 && gh > 0)
            {
                if (penX + gw + 2 > atlasW)
                {
                    penX = 2;
                    penY += rowH + 2;
                    rowH = 0;
                }
                if (penY + gh + 2 <= atlasH)
                {
                    for (int row = 0; row < gh; ++row)
                    {
                        std::memcpy(pixels.data() + static_cast<size_t>(penY + row) * atlasW + penX,
                                    bmp + static_cast<size_t>(row) * gw,
                                    static_cast<size_t>(gw));
                    }
                    bg.u0 = static_cast<float>(penX) / static_cast<float>(atlasW);
                    bg.v0 = static_cast<float>(penY) / static_cast<float>(atlasH);
                    bg.u1 = static_cast<float>(penX + gw) / static_cast<float>(atlasW);
                    bg.v1 = static_cast<float>(penY + gh) / static_cast<float>(atlasH);
                    bg.xoff = static_cast<float>(xoff);
                    bg.yoff = static_cast<float>(yoff);
                    bg.w = static_cast<float>(gw);
                    bg.h = static_cast<float>(gh);
                    penX += gw + 2;
                    rowH = std::max(rowH, gh);
                }
            }
            if (bmp != nullptr)
                stbtt_FreeSDF(bmp, nullptr);
            out.glyphs[cp] = bg;
        }

        if (out.texId == 0u)
            g.GenTextures(1, &out.texId);
        out.texW = atlasW;
        out.texH = atlasH;
        g.BindTexture(GSGL::kTexture2D, out.texId);
        if (g.PixelStorei)
            g.PixelStorei(0x0CF5u /* GL_UNPACK_ALIGNMENT */, 1);
        g.TexImage2D(GSGL::kTexture2D, 0, 0x8229 /* GL_R8 */, atlasW, atlasH, 0, 0x1903 /* GL_RED */, GSGL::kUnsignedByte, pixels.data());
        g.TexParameteri(GSGL::kTexture2D, GSGL::kTextureMinFilter, GSGL::kLinear);
        g.TexParameteri(GSGL::kTexture2D, GSGL::kTextureMagFilter, GSGL::kLinear);
        g.TexParameteri(GSGL::kTexture2D, GSGL::kTextureWrapS, GSGL::kClampToEdge);
        g.TexParameteri(GSGL::kTexture2D, GSGL::kTextureWrapT, GSGL::kClampToEdge);
        out.ready = true;
        return true;
    }

    inline GSGL::GLuint compileProgram(const GSGL::Api &g, const char *vsSrc, const char *fsSrc)
    {
        auto compileOne = [&](GSGL::GLenum kind, const char *src) -> GSGL::GLuint
        {
            const GSGL::GLuint sh = g.CreateShader(kind);
            if (!sh)
                return 0u;
            g.ShaderSource(sh, 1, &src, nullptr);
            g.CompileShader(sh);
            GSGL::GLint ok = 0;
            g.GetShaderiv(sh, GSGL::kCompileStatus, &ok);
            if (!ok)
            {
                g.DeleteShader(sh);
                return 0u;
            }
            return sh;
        };
        const GSGL::GLuint vs = compileOne(GSGL::kVertexShader, vsSrc);
        const GSGL::GLuint fs = compileOne(GSGL::kFragmentShader, fsSrc);
        if (!vs || !fs)
        {
            if (vs) g.DeleteShader(vs);
            if (fs) g.DeleteShader(fs);
            return 0u;
        }
        const GSGL::GLuint prog = g.CreateProgram();
        g.AttachShader(prog, vs);
        g.AttachShader(prog, fs);
        g.LinkProgram(prog);
        g.DeleteShader(vs);
        g.DeleteShader(fs);
        GSGL::GLint linked = 0;
        g.GetProgramiv(prog, GSGL::kLinkStatus, &linked);
        if (!linked)
        {
            g.DeleteProgram(prog);
            return 0u;
        }
        return prog;
    }

    struct TextRenderer
    {
        bool initAttempted = false;
        SdfFontAtlas bodyAtlas;
        SdfFontAtlas displayAtlas;
        GSGL::GLuint prog = 0;
        GSGL::GLuint vao = 0;
        GSGL::GLuint vbo = 0;
        GSGL::GLint locInvSize = -1;
        GSGL::GLint locTex = -1;
        GSGL::GLint locShadowOff = -1;
        GSGL::GLint locOutlineWidth = -1;
        GSGL::GLint locSoftness = -1;
        std::vector<TextGlVertex> verts;

        static constexpr const char *kTextVs = R"(#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColTop;
layout(location = 3) in vec4 aColBot;
uniform vec2 uInvSize;
out vec2 vUV;
out vec4 vColTop;
out vec4 vColBot;
void main()
{
    gl_Position = vec4(aPos * uInvSize * 2.0 - 1.0, 0.0, 1.0);
    vUV = aUV;
    vColTop = aColTop;
    vColBot = aColBot;
}
)";

        static constexpr const char *kTextFs = R"(#version 330 core
in vec2 vUV;
in vec4 vColTop;
in vec4 vColBot;
layout(location = 0, index = 0) out vec4 oColor;
layout(location = 0, index = 1) out vec4 oBlend;
uniform sampler2D uTex;
uniform vec2 uShadowOff;
uniform float uOutlineWidth;
uniform float uSoftness;
void main()
{
    float d = texture(uTex, vUV).r;
    float edge = 180.0 / 255.0;
    float fw = length(fwidth(vUV) * 1024.0);
    float aa = clamp(max(uSoftness, fw * 0.085), 0.015, 0.085);

    float fillA = smoothstep(edge - aa, edge + aa, d);
    float outEdge = max(0.10, edge - uOutlineWidth);
    float outA = smoothstep(outEdge - aa * 1.15, outEdge + aa * 1.15, d);

    float ds = texture(uTex, vUV - uShadowOff).r;
    float shadA = smoothstep(outEdge - aa * 2.2, edge + aa * 1.5, ds) * 0.52;

    float gradT = clamp(vColTop.a, 0.0, 1.0);
    vec3 fillRgb = mix(vColTop.rgb, vColBot.rgb, gradT);
    vec3 outlineRgb = vec3(0.038, 0.042, 0.056);
    vec3 shadowRgb = vec3(0.015, 0.015, 0.022);

    float totalA = max(max(fillA, outA), shadA);
    if (totalA <= 0.002)
        discard;

    vec3 col = shadowRgb * shadA;
    col = mix(col, outlineRgb, outA);
    col = mix(col, fillRgb, fillA);
    oColor = vec4(col / max(totalA, 0.0001), 0.502);
    oBlend = vec4(totalA * vColBot.a);
}
)";

        bool ensureReady(const GSGL::Api &g)
        {
            if (initAttempted)
                return prog != 0u && bodyAtlas.ready;
            initAttempted = true;

            prog = compileProgram(g, kTextVs, kTextFs);
            if (!prog)
                return false;

            locInvSize = g.GetUniformLocation(prog, "uInvSize");
            locTex = g.GetUniformLocation(prog, "uTex");
            locShadowOff = g.GetUniformLocation(prog, "uShadowOff");
            locOutlineWidth = g.GetUniformLocation(prog, "uOutlineWidth");
            locSoftness = g.GetUniformLocation(prog, "uSoftness");

            g.GenVertexArrays(1, &vao);
            g.GenBuffers(1, &vbo);
            g.BindVertexArray(vao);
            g.BindBuffer(0x8892 /* GL_ARRAY_BUFFER */, vbo);
            const GSGL::GLsizei stride = static_cast<GSGL::GLsizei>(sizeof(TextGlVertex));
            g.EnableVertexAttribArray(0);
            g.VertexAttribPointer(0, 2, 0x1406u /* GL_FLOAT */, 0u /* GL_FALSE */, stride, reinterpret_cast<const void *>(offsetof(TextGlVertex, x)));
            g.EnableVertexAttribArray(1);
            g.VertexAttribPointer(1, 2, 0x1406u /* GL_FLOAT */, 0u /* GL_FALSE */, stride, reinterpret_cast<const void *>(offsetof(TextGlVertex, u)));
            g.EnableVertexAttribArray(2);
            g.VertexAttribPointer(2, 4, 0x1406u /* GL_FLOAT */, 0u /* GL_FALSE */, stride, reinterpret_cast<const void *>(offsetof(TextGlVertex, r0)));
            g.EnableVertexAttribArray(3);
            g.VertexAttribPointer(3, 4, 0x1406u /* GL_FLOAT */, 0u /* GL_FALSE */, stride, reinterpret_cast<const void *>(offsetof(TextGlVertex, r1)));

            std::filesystem::path base = ".";
            const std::filesystem::path ini(basara::settings::iniPath());
            const std::filesystem::path fontsDir = basara::recomp_launcher::resolveBundledSubdir(
                std::filesystem::path("translations") / "fonts",
                ini.has_parent_path() ? ini.parent_path() : std::filesystem::path());
            if (fontsDir.filename() == "fonts" && fontsDir.parent_path().filename() == "translations" &&
                fontsDir.parent_path().has_parent_path())
            {
                base = fontsDir.parent_path().parent_path();
            }

            const std::vector<std::filesystem::path> bodyPaths = {
                base / "translations" / "fonts" / "BarlowSemiCondensed-SemiBold.ttf",
                base / "translations" / "fonts" / "BarlowSemiCondensed-Bold.ttf",
                std::filesystem::path("translations/fonts/BarlowSemiCondensed-SemiBold.ttf"),
                std::filesystem::path("C:/Windows/Fonts/segoeuib.ttf"),
                std::filesystem::path("C:/Windows/Fonts/arialbd.ttf")
            };
            const std::vector<std::filesystem::path> dispPaths = {
                base / "translations" / "fonts" / "BarlowSemiCondensed-ExtraBold.ttf",
                base / "translations" / "fonts" / "BarlowSemiCondensed-Bold.ttf",
                std::filesystem::path("translations/fonts/BarlowSemiCondensed-ExtraBold.ttf"),
                base / "translations" / "fonts" / "BarlowSemiCondensed-SemiBold.ttf",
                std::filesystem::path("C:/Windows/Fonts/segoeuib.ttf")
            };

            if (!loadAndBakeAtlas(bodyPaths, 42.0f, g, bodyAtlas))
                return false;
            if (!loadAndBakeAtlas(dispPaths, 44.0f, g, displayAtlas))
                displayAtlas = bodyAtlas;

            basara::text_bridge::setGsBackendReady(true);
            return true;
        }

        void destroy(const GSGL::Api &g)
        {
            if (displayAtlas.texId != 0u && displayAtlas.texId != bodyAtlas.texId)
                g.DeleteTextures(1, &displayAtlas.texId);
            if (bodyAtlas.texId != 0u)
                g.DeleteTextures(1, &bodyAtlas.texId);
            bodyAtlas.texId = 0u;
            displayAtlas.texId = 0u;
            bodyAtlas.ready = false;
            displayAtlas.ready = false;
            if (vbo) { g.DeleteBuffers(1, &vbo); vbo = 0u; }
            if (vao) { g.DeleteVertexArrays(1, &vao); vao = 0u; }
            if (prog) { g.DeleteProgram(prog); prog = 0u; }
            initAttempted = false;
        }

        static float measureWidth(const SdfFontAtlas &atlas, const std::string &line, float scaleEmX) noexcept
        {
            float w = 0.0f;
            size_t i = 0u;
            while (i < line.size())
            {
                const uint32_t cp = basara::text_bridge::nextUtf8(line, i);
                if (const BakedGlyph *bg = atlas.findGlyph(cp))
                    w += bg->xadvance * scaleEmX;
            }
            return w;
        }

        static std::vector<std::string> wrapLines(const SdfFontAtlas &atlas,
                                                  const std::string &text,
                                                  float scaleEmX,
                                                  float maxW)
        {
            std::vector<std::string> out;
            if (text.empty())
                return out;
            size_t pos = 0u;
            while (pos <= text.size())
            {
                const size_t nl = text.find('\n', pos);
                const std::string para = (nl == std::string::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
                if (maxW <= 16.0f || para.empty())
                {
                    out.push_back(para);
                }
                else
                {
                    std::string cur;
                    size_t i = 0u;
                    while (i < para.size())
                    {
                        while (i < para.size() && para[i] == ' ') ++i;
                        if (i >= para.size()) break;
                        size_t j = i;
                        while (j < para.size() && para[j] != ' ') ++j;
                        const std::string word = para.substr(i, j - i);
                        i = j;
                        const std::string trial = cur.empty() ? word : (cur + " " + word);
                        if (cur.empty() || measureWidth(atlas, trial, scaleEmX) <= maxW)
                            cur = trial;
                        else
                        {
                            out.push_back(cur);
                            cur = word;
                        }
                    }
                    if (!cur.empty() || out.empty())
                        out.push_back(cur);
                }
                if (nl == std::string::npos)
                    break;
                pos = nl + 1u;
            }
            return out;
        }

        template <typename SetupGlFn>
        void drawCmd(const GSGL::Api &g,
                     const basara::text_bridge::DrawTextCmd &cmd,
                     float rtPxW,
                     float rtPxH,
                     float displayFieldH,
                     bool hud43,
                     float hudXScale,
                     float fieldOfxGsPx,
                     float fieldOfyGsPx,
                     SetupGlFn &&setupGlForText)
        {
            if (!ensureReady(g) || cmd.text.empty() || cmd.a == 0u || rtPxW <= 1.0f || rtPxH <= 1.0f)
                return;

            const SdfFontAtlas &atlas = cmd.isHeader ? displayAtlas : bodyAtlas;
            if (!atlas.ready || atlas.texId == 0u)
                return;

            const float sx = rtPxW / 512.0f;
            const float sy = displayFieldH / 448.0f;
            const float effHudScale = (hud43 && cmd.respectHud43) ? hudXScale : 1.0f;
            const float centerX = rtPxW * 0.5f;

            // Calibrate vertical em-size so Latin capital letter height matches PS2 square glyph cell visually (~0.86x fontPs2H).
            const float desiredVirtualCapH = std::clamp(cmd.fontPs2H * 0.86f, 9.0f, 48.0f);
            float baseScaleY = (desiredVirtualCapH * sy) / std::max(atlas.capHeightPx, 8.0f);
            float baseScaleX = ((desiredVirtualCapH * sx) / std::max(atlas.capHeightPx, 8.0f)) * effHudScale * cmd.horizScale;

            float effMaxW = (cmd.maxPs2W > 0.0f) ? (cmd.maxPs2W * sx * effHudScale) : 0.0f;
            const float lineStepMult = (cmd.maxBoxPs2H > 8.0f) ? 1.06f : 1.12f;
            float lineStep = cmd.fontPs2H * sy * lineStepMult;
            std::vector<std::string> lines;
            if (cmd.singleLineFit && effMaxW > 12.0f && cmd.text.find('\n') == std::string::npos)
            {
                const float rawW = measureWidth(atlas, cmd.text, baseScaleX);
                if (rawW > effMaxW)
                {
                    const float ratio = effMaxW / rawW;
                    // First condense horizontally up to 0.72x, then proportionally reduce height if still needed.
                    const float hSquish = std::max(0.72f, ratio);
                    const float vSquish = std::clamp(ratio / hSquish, 0.74f, 1.0f);
                    baseScaleX *= ratio;
                    baseScaleY *= vSquish;
                    lineStep *= vSquish;
                }
                lines.push_back(cmd.text);
            }
            else
            {
                lines = wrapLines(atlas, cmd.text, baseScaleX, effMaxW);
            }

            if (cmd.maxBoxPs2H > 8.0f && !lines.empty())
            {
                const float maxBoxPxH = cmd.maxBoxPs2H * sy;
                auto computeBlockPxH = [&]() noexcept {
                    const float capPx = atlas.capHeightPx * baseScaleY;
                    return static_cast<float>(lines.size() - 1u) * lineStep + capPx * 1.10f;
                };
                for (int step = 0; step < 8 && computeBlockPxH() > maxBoxPxH; ++step)
                {
                    baseScaleX *= 0.89f;
                    baseScaleY *= 0.89f;
                    lineStep *= 0.89f;
                    if (!cmd.singleLineFit || cmd.text.find('\n') != std::string::npos)
                        lines = wrapLines(atlas, cmd.text, baseScaleX, effMaxW);
                }
            }

            if (lines.empty())
                return;

            const float virtualAnchorX = cmd.ps2X * sx - fieldOfxGsPx;
            const float anchorX = (hud43 && cmd.respectHud43)
                ? (centerX + (virtualAnchorX - centerX) * hudXScale)
                : virtualAnchorX;
            const float startY = cmd.ps2Y * sy - fieldOfyGsPx;

            const float cr = static_cast<float>(cmd.r) / 255.0f;
            const float cg = static_cast<float>(cmd.g) / 255.0f;
            const float cb = static_cast<float>(cmd.b) / 255.0f;
            const float ca = static_cast<float>(cmd.a) / 255.0f;

            // Subtle Basara pearl-cream sheen top -> warm slate-ivory bottom
            const float topR = std::min(1.0f, cr * 1.05f);
            const float topG = std::min(1.0f, cg * 1.05f);
            const float topB = std::min(1.0f, cb * 1.05f);
            const float botR = cr * 0.84f;
            const float botG = cg * 0.86f;
            const float botB = cb * 0.90f;

            verts.clear();
            verts.reserve(cmd.text.size() * 6u);

            float curY = startY;
            float capPaddingY = std::max(0.0f, (cmd.fontPs2H * sy - desiredVirtualCapH * sy) * 0.5f);
            if (cmd.centerBoxV && cmd.maxBoxPs2H > 8.0f)
            {
                const float capPx = atlas.capHeightPx * baseScaleY;
                const float actualBlockH = static_cast<float>(lines.size() - 1u) * lineStep + capPx;
                const float maxBoxPxH = cmd.maxBoxPs2H * sy;
                curY = startY + std::max(0.0f, (maxBoxPxH - actualBlockH) * 0.5f);
                capPaddingY = 0.0f;
            }
            for (const std::string &ln : lines)
            {
                const float lw = measureWidth(atlas, ln, baseScaleX);
                float penX = anchorX;
                if (cmd.centered)
                    penX = anchorX - lw * 0.5f;
                else if (cmd.rightAligned)
                    penX = anchorX - lw;

                const float baselineY = curY + capPaddingY + atlas.capHeightPx * baseScaleY;
                size_t i = 0u;
                while (i < ln.size())
                {
                    const uint32_t cp = basara::text_bridge::nextUtf8(ln, i);
                    const BakedGlyph *bg = atlas.findGlyph(cp);
                    if (!bg)
                        continue;
                    if (bg->w > 0.0f && bg->h > 0.0f)
                    {
                        const float x0 = penX + bg->xoff * baseScaleX;
                        const float y0 = baselineY + bg->yoff * baseScaleY;
                        const float x1 = x0 + bg->w * baseScaleX;
                        const float y1 = y0 + bg->h * baseScaleY;

                        const TextGlVertex v00{x0, y0, bg->u0, bg->v0, topR, topG, topB, 0.0f, botR, botG, botB, ca};
                        const TextGlVertex v10{x1, y0, bg->u1, bg->v0, topR, topG, topB, 0.0f, botR, botG, botB, ca};
                        const TextGlVertex v01{x0, y1, bg->u0, bg->v1, topR, topG, topB, 1.0f, botR, botG, botB, ca};
                        const TextGlVertex v11{x1, y1, bg->u1, bg->v1, topR, topG, topB, 1.0f, botR, botG, botB, ca};
                        verts.push_back(v00);
                        verts.push_back(v10);
                        verts.push_back(v01);
                        verts.push_back(v10);
                        verts.push_back(v11);
                        verts.push_back(v01);
                    }
                    penX += bg->xadvance * baseScaleX;
                }
                curY += lineStep;
            }

            if (verts.empty())
                return;

            setupGlForText(prog, vao, atlas.texId);
            g.Uniform2f(locInvSize, 1.0f / rtPxW, 1.0f / rtPxH);
            g.Uniform1i(locTex, 0);
            g.Uniform2f(locShadowOff, 1.35f / static_cast<float>(atlas.texW), 1.65f / static_cast<float>(atlas.texH));
            g.Uniform1f(locOutlineWidth, cmd.fontPs2H >= 20.0f ? 0.24f : 0.28f);
            g.Uniform1f(locSoftness, 0.032f);

            g.BindBuffer(0x8892 /* GL_ARRAY_BUFFER */, vbo);
            g.BufferData(0x8892 /* GL_ARRAY_BUFFER */,
                         static_cast<GSGL::GLsizeiptr>(verts.size() * sizeof(TextGlVertex)),
                         verts.data(),
                         GSGL::kStreamDraw);
            g.DrawArrays(GSGL::kTriangles, 0, static_cast<GSGL::GLsizei>(verts.size()));
        }
    };
} // namespace basara::gl_text
