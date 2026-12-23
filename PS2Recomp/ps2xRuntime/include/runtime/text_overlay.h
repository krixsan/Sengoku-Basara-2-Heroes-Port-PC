#pragma once

#include "runtime/basara_settings.h"
#include "runtime/basara_text_bridge.h"

#include <raylib.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace basara::text_overlay
{
    struct DrawTextCmd
    {
        float ps2X = 0.0f;      // PS2 512x448 virtual coordinate (0..512)
        float ps2Y = 0.0f;      // PS2 512x448 virtual coordinate (0..448)
        float maxPs2W = 0.0f;   // 0 = single line / unclamped
        float fontPs2H = 18.0f; // Nominal glyph height in PS2 pixels
        uint8_t r = 242;
        uint8_t g = 238;
        uint8_t b = 229;
        uint8_t a = 255;
        bool centered = false;
        bool rightAligned = false;
        bool respectHud43 = true;
        bool isModal = false;
        std::string text;
        float horizScale = 1.0f;
        bool isHeader = false;
        bool singleLineFit = false;
    };

    struct State
    {
        std::mutex mutex;
        bool fontAttempted = false;
        bool hasCustomFont = false;
        Font uiFont{};
        bool displayFontAttempted = false;
        bool hasDisplayFont = false;
        Font displayFont{};
        std::vector<DrawTextCmd> frameQueue;
    };

    inline State &state()
    {
        static State s;
        return s;
    }

    inline std::vector<int> buildLatinCodepoints()
    {
        std::vector<int> cps;
        cps.reserve(720);
        for (int c = 0x0020; c <= 0x024F; ++c) cps.push_back(c); // Basic Latin + Latin-1 + Latin Extended A/B
        for (int c = 0x2010; c <= 0x2044; ++c) cps.push_back(c); // Hyphens, dashes, quotes, ellipsis, bullets
        for (int c = 0x2190; c <= 0x2193; ++c) cps.push_back(c); // Arrow glyphs
        cps.push_back(0x25CB); // White circle
        cps.push_back(0x25CF); // Black circle
        cps.push_back(0x25B3); // White triangle
        cps.push_back(0x25A1); // White square
        cps.push_back(0x2605); // Black star
        cps.push_back(0x2606); // White star
        cps.push_back(0x266A); // Musical eighth note
        cps.push_back(0x00D7); // Multiplication sign (Cross)
        return cps;
    }

    inline std::filesystem::path fontBaseDir()
    {
        const std::filesystem::path ini(basara::settings::iniPath());
        const std::filesystem::path resolved = basara::recomp_launcher::resolveBundledSubdir(
            std::filesystem::path("translations") / "fonts",
            ini.has_parent_path() ? ini.parent_path() : std::filesystem::path());
        if (resolved.filename() == "fonts" && resolved.parent_path().filename() == "translations")
        {
            const std::filesystem::path base = resolved.parent_path().parent_path();
            return base.empty() ? std::filesystem::path(".") : base;
        }
        return std::filesystem::path(".");
    }

    inline Font loadFontFromCandidates(const std::vector<std::filesystem::path> &candidates, int bakePx, bool &hasCustomOut)
    {
        std::vector<int> cps = buildLatinCodepoints();
        std::error_code ec;
        for (const auto &p : candidates)
        {
            if (!std::filesystem::is_regular_file(p, ec))
                continue;
            Font f = LoadFontEx(p.string().c_str(), bakePx, cps.data(), static_cast<int>(cps.size()));
            if (f.texture.id != 0 && f.glyphCount > 0)
            {
                SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
                hasCustomOut = true;
                return f;
            }
            if (f.texture.id != 0)
                UnloadFont(f);
        }
        hasCustomOut = false;
        return GetFontDefault();
    }

    inline Font getUiFontHost()
    {
        auto &st = state();
        if (!st.fontAttempted)
        {
            st.fontAttempted = true;
            const std::filesystem::path base = fontBaseDir();
            const std::vector<std::filesystem::path> candidates = {
                base / "translations" / "fonts" / "BarlowSemiCondensed-SemiBold.ttf",
                base / "translations" / "fonts" / "BarlowSemiCondensed-Bold.ttf",
                std::filesystem::path("translations/fonts/BarlowSemiCondensed-SemiBold.ttf"),
                std::filesystem::path("C:/Windows/Fonts/segoeuib.ttf"),
                std::filesystem::path("C:/Windows/Fonts/segoeui.ttf"),
                std::filesystem::path("C:/Windows/Fonts/arialbd.ttf"),
                std::filesystem::path("C:/Windows/Fonts/arial.ttf")
            };
            st.uiFont = loadFontFromCandidates(candidates, 56, st.hasCustomFont);
        }
        return st.hasCustomFont ? st.uiFont : GetFontDefault();
    }

    inline Font getDisplayFontHost()
    {
        auto &st = state();
        if (!st.displayFontAttempted)
        {
            st.displayFontAttempted = true;
            const std::filesystem::path base = fontBaseDir();
            const std::vector<std::filesystem::path> candidates = {
                base / "translations" / "fonts" / "BarlowSemiCondensed-ExtraBold.ttf",
                base / "translations" / "fonts" / "BarlowSemiCondensed-Bold.ttf",
                std::filesystem::path("translations/fonts/BarlowSemiCondensed-ExtraBold.ttf"),
                base / "translations" / "fonts" / "BarlowSemiCondensed-SemiBold.ttf",
                std::filesystem::path("C:/Windows/Fonts/segoeuib.ttf")
            };
            st.displayFont = loadFontFromCandidates(candidates, 56, st.hasDisplayFont);
        }
        return st.hasDisplayFont ? st.displayFont : getUiFontHost();
    }

    inline void shutdown()
    {
        auto &st = state();
        std::lock_guard<std::mutex> lock(st.mutex);
        st.frameQueue.clear();
        if (st.hasCustomFont && st.uiFont.texture.id != 0)
        {
            UnloadFont(st.uiFont);
            st.uiFont = {};
            st.hasCustomFont = false;
        }
        if (st.hasDisplayFont && st.displayFont.texture.id != 0)
        {
            UnloadFont(st.displayFont);
            st.displayFont = {};
            st.hasDisplayFont = false;
        }
        st.fontAttempted = false;
        st.displayFontAttempted = false;
    }

    inline float measureLineWidth(const Font &font, const std::string &line, float fontSize, float spacing)
    {
        if (line.empty())
            return 0.0f;
        return MeasureTextEx(font, line.c_str(), fontSize, spacing).x;
    }

    inline std::vector<std::string> wrapUtf8Text(const Font &font,
                                                 const std::string &text,
                                                 float fontSize,
                                                 float spacing,
                                                 float maxWidth)
    {
        std::vector<std::string> out;
        if (text.empty())
            return out;

        size_t pos = 0;
        while (pos <= text.size())
        {
            const size_t nl = text.find('\n', pos);
            const std::string para = (nl == std::string::npos) ? text.substr(pos) : text.substr(pos, nl - pos);

            if (maxWidth <= 20.0f || para.empty())
            {
                out.push_back(para);
            }
            else
            {
                std::string cur;
                size_t i = 0;
                while (i < para.size())
                {
                    while (i < para.size() && para[i] == ' ')
                        ++i;
                    if (i >= para.size())
                        break;
                    size_t j = i;
                    while (j < para.size() && para[j] != ' ')
                        ++j;
                    const std::string word = para.substr(i, j - i);
                    i = j;

                    const std::string trial = cur.empty() ? word : (cur + " " + word);
                    if (cur.empty() || measureLineWidth(font, trial, fontSize, spacing) <= maxWidth)
                    {
                        cur = trial;
                    }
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

    inline void drawTextShadowed(const Font &font,
                                 const std::string &line,
                                 float x,
                                 float y,
                                 float fontSize,
                                 float spacing,
                                 Color col)
    {
        if (line.empty() || col.a == 0)
            return;
        const float outline = std::clamp(fontSize * 0.036f, 0.85f, 1.45f);
        const float dropX = outline + std::max(0.8f, fontSize * 0.025f);
        const float dropY = outline + std::max(1.0f, fontSize * 0.032f);
        const Color outCol{10, 11, 14, static_cast<unsigned char>((static_cast<unsigned>(col.a) * 208u) / 255u)};
        const Color dropCol{4, 4, 6, static_cast<unsigned char>((static_cast<unsigned>(col.a) * 140u) / 255u)};
        DrawTextEx(font, line.c_str(), Vector2{x + dropX, y + dropY}, fontSize, spacing, dropCol);
        static constexpr float kDirs[4][2] = {
            {-1.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, -1.0f}, {0.0f, 1.0f}
        };
        for (const auto &d : kDirs)
            DrawTextEx(font, line.c_str(), Vector2{x + d[0] * outline, y + d[1] * outline}, fontSize, spacing, outCol);
        DrawTextEx(font, line.c_str(), Vector2{x, y}, fontSize, spacing, col);
    }

    inline void drawWrappedSubtitleBox(const Rectangle &dstRect,
                                       const std::string &speaker,
                                       const std::string &text)
    {
        if (text.empty() || dstRect.width < 120.0f || dstRect.height < 120.0f)
            return;

        const Font font = getUiFontHost();
        const Font spkFont = getDisplayFontHost();
        const float textFs = std::clamp(dstRect.height * 0.038f, 18.0f, 32.0f);
        const float spkFs = std::max(15.0f, textFs - 3.0f);
        const float spacing = std::max(0.4f, textFs * 0.025f);
        const float lineStep = textFs * 1.15f;
        const float maxTextW = std::max(260.0f, dstRect.width * 0.76f);

        const std::vector<std::string> lines = wrapUtf8Text(font, text, textFs, spacing, maxTextW);
        if (lines.empty())
            return;

        float longestW = measureLineWidth(spkFont, speaker, spkFs, spacing);
        for (const std::string &ln : lines)
            longestW = std::max(longestW, measureLineWidth(font, ln, textFs, spacing));

        const float padX = 22.0f;
        const float padY = 10.0f;
        const float spkGap = speaker.empty() ? 0.0f : (spkFs + 5.0f);
        const float boxW = std::min(maxTextW + padX * 2.0f, longestW + padX * 2.0f);
        const float boxH = spkGap + static_cast<float>(lines.size()) * lineStep + padY * 2.0f;

        const float bx = dstRect.x + (dstRect.width - boxW) * 0.5f;
        const float by = std::min(dstRect.y + dstRect.height - boxH - 12.0f,
                                  dstRect.y + dstRect.height * 0.87f - boxH * 0.5f);

        DrawRectangleRounded(Rectangle{bx, by, boxW, boxH}, 0.16f, 6, Color{8, 10, 14, 212});
        DrawRectangle(static_cast<int>(bx + 12.0f), static_cast<int>(by), std::max(24, static_cast<int>(boxW - 24.0f)), 2, Color{217, 174, 87, 230});

        float curY = by + padY;
        if (!speaker.empty())
        {
            const float sw = measureLineWidth(spkFont, speaker, spkFs, spacing);
            drawTextShadowed(spkFont, speaker, bx + (boxW - sw) * 0.5f, curY, spkFs, spacing, Color{238, 198, 111, 255});
            curY += spkGap;
        }
        for (const std::string &ln : lines)
        {
            const float lw = measureLineWidth(font, ln, textFs, spacing);
            drawTextShadowed(font, ln, bx + (boxW - std::min(lw, boxW - padX)) * 0.5f, curY, textFs, spacing, Color{244, 240, 232, 255});
            curY += lineStep;
        }
    }

    inline void pushFrameDrawCmd(DrawTextCmd cmd)
    {
        if (cmd.text.empty())
            return;
        auto &st = state();
        std::lock_guard<std::mutex> lock(st.mutex);
        if (st.frameQueue.size() < 256u)
            st.frameQueue.push_back(std::move(cmd));
    }

    inline void pushBridgeCmd(const basara::text_bridge::DrawTextCmd &src)
    {
        DrawTextCmd dst;
        dst.ps2X = src.ps2X;
        dst.ps2Y = src.ps2Y;
        dst.maxPs2W = src.maxPs2W;
        dst.fontPs2H = src.fontPs2H;
        dst.r = src.r;
        dst.g = src.g;
        dst.b = src.b;
        dst.a = src.a;
        dst.centered = src.centered;
        dst.rightAligned = src.rightAligned;
        dst.respectHud43 = src.respectHud43;
        dst.isModal = src.isModal;
        dst.text = src.text;
        dst.horizScale = src.horizScale;
        dst.isHeader = src.isHeader;
        dst.singleLineFit = src.singleLineFit;
        pushFrameDrawCmd(std::move(dst));
    }

    inline void clearFrameQueue()
    {
        auto &st = state();
        std::lock_guard<std::mutex> lock(st.mutex);
        st.frameQueue.clear();
    }

    inline void renderQueuedFrame(const Rectangle &dstRect, bool hud43Active)
    {
        std::vector<DrawTextCmd> cmds;
        {
            auto &st = state();
            std::lock_guard<std::mutex> lock(st.mutex);
            if (st.frameQueue.empty())
                return;
            cmds.swap(st.frameQueue);
        }

        if (basara::settings::textLanguage() == 0 || dstRect.width < 64.0f || dstRect.height < 64.0f)
            return;

        Rectangle hudRect = dstRect;
        if (hud43Active && dstRect.height > 0.0f)
        {
            const float w43 = dstRect.height * (4.0f / 3.0f);
            if (w43 < dstRect.width)
            {
                hudRect.x = dstRect.x + (dstRect.width - w43) * 0.5f;
                hudRect.width = w43;
            }
        }

        size_t firstModalIdx = cmds.size();
        for (size_t i = 0; i < cmds.size(); ++i)
        {
            if (cmds[i].isModal)
            {
                firstModalIdx = i;
                break;
            }
        }

        const Font bodyFont = getUiFontHost();
        const Font headerFont = getDisplayFontHost();
        for (size_t i = 0; i < cmds.size(); ++i)
        {
            const auto &cmd = cmds[i];
            if (firstModalIdx < cmds.size() && i < firstModalIdx && !cmd.isModal)
                continue;
            if (cmd.ps2Y < 0.0f || cmd.ps2Y + cmd.fontPs2H > 448.0f)
                continue;
            const Font &font = cmd.isHeader ? headerFont : bodyFont;
            const Rectangle &area = cmd.respectHud43 ? hudRect : dstRect;
            const float sx = area.width / 512.0f;
            const float sy = area.height / 448.0f;
            // Calibrate Raylib TrueType size to match PS2 kanji visual cap-height (~1.18x).
            float fs = std::clamp(cmd.fontPs2H * sy * 1.18f, 11.0f, 68.0f);
            float spacing = std::clamp(fs * 0.022f * std::clamp(cmd.horizScale, 0.72f, 1.12f), 0.25f, 2.5f);
            const float maxHostW = (cmd.maxPs2W > 0.0f) ? (cmd.maxPs2W * sx) : 0.0f;

            std::vector<std::string> lines;
            if (cmd.singleLineFit && maxHostW > 12.0f && cmd.text.find('\n') == std::string::npos)
            {
                const float rawW = measureLineWidth(font, cmd.text, fs, spacing);
                if (rawW > maxHostW)
                {
                    const float ratio = maxHostW / rawW;
                    spacing = std::max(0.0f, spacing * ratio);
                    fs = std::max(10.0f, fs * std::clamp(ratio, 0.68f, 1.0f));
                }
                lines.push_back(cmd.text);
            }
            else
            {
                lines = wrapUtf8Text(font, cmd.text, fs, spacing, maxHostW);
            }

            const Color col{cmd.r, cmd.g, cmd.b, cmd.a};
            float curY = area.y + cmd.ps2Y * sy;
            const float anchorX = area.x + cmd.ps2X * sx;
            const float lineStep = cmd.fontPs2H * sy * 1.12f;
            for (const std::string &ln : lines)
            {
                const float lw = measureLineWidth(font, ln, fs, spacing);
                float drawX = anchorX;
                if (cmd.centered) drawX = anchorX - lw * 0.5f;
                else if (cmd.rightAligned) drawX = anchorX - lw;
                drawTextShadowed(font, ln, drawX, curY, fs, spacing, col);
                curY += lineStep;
            }
        }
    }
} // namespace basara::text_overlay
