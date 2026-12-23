// Sengoku Basara 2: Heroes (SLPM-66848) - AAA Native Win32 + Direct3D 11 + Custom Vector ImGui Launcher
// Frameless borderless obsidian window with full-bleed widescreen key art, ambient ember particles,
// custom owner-drawn segmented controls / slim precision sliders / pill switches, and full PC config suite.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <windowsx.h>
#include <bcrypt.h>
#include <commdlg.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <xinput.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace fs = std::filesystem;

namespace
{
    constexpr const wchar_t *kAppUserModelId = L"capcom.sengokubasara2.heroes.launcher.v3";
    constexpr const wchar_t *kWindowClass = L"Basara2AaaLauncherWnd";
    constexpr const wchar_t *kWindowTitle = L"Sengoku Basara 2: Heroes";
    constexpr const char *kExpectedElfSha256 = "f17da9ecb78e724475d38f20a87fe387d20b01ae3a7d544241acb6603c6232a4";

    constexpr int IDR_ICON_APP = 1;
    constexpr int IDR_PNG_COVER = 102;
    constexpr int IDR_PNG_ICON0 = 103;
    constexpr int IDR_PNG_HERO = 104;

    // Segoe Fluent Icons
    constexpr const char *IC_PLAY = "\uE768";
    constexpr const char *IC_STOP = "\uE71A";
    constexpr const char *IC_SETTINGS = "\uE713";
    constexpr const char *IC_GAMEPAD = "\uE7FC";
    constexpr const char *IC_FOLDER = "\uE8B7";
    constexpr const char *IC_CHECK = "\uE73E";
    constexpr const char *IC_REFRESH = "\uE72C";
    constexpr const char *IC_GLOBE = "\uE774";
    constexpr const char *IC_CHEVDOWN = "\uE70D";
    constexpr const char *IC_WARN = "\uE7BA";
    constexpr const char *IC_MINIMIZE = "\uE921";
    constexpr const char *IC_CLOSE = "\uE8BB";

    // Direct3D 11 globals
    ID3D11Device *g_pd3dDevice = nullptr;
    ID3D11DeviceContext *g_pd3dDeviceContext = nullptr;
    IDXGISwapChain *g_pSwapChain = nullptr;
    ID3D11RenderTargetView *g_mainRenderTargetView = nullptr;
    UINT g_resizeWidth = 0;
    UINT g_resizeHeight = 0;
    float g_dpiScale = 1.0f;

    // Typography hierarchy
    ImFont *g_fontBody = nullptr;      // SourceSansPro Regular 15.5px
    ImFont *g_fontSemi = nullptr;      // SourceSansPro Semibold 15.5px
    ImFont *g_fontSmall = nullptr;     // SourceSansPro Regular 13px
    ImFont *g_fontEyebrow = nullptr;   // SourceSansPro Semibold 11.5px
    ImFont *g_fontHeroBig = nullptr;   // Bahnschrift Bold 52px
    ImFont *g_fontHeroSub = nullptr;   // Bahnschrift 21px
    ImFont *g_fontCta = nullptr;       // Bahnschrift 18px
    ImFont *g_fontMono = nullptr;      // CascadiaMono 13px

    struct TextureAsset
    {
        ID3D11ShaderResourceView *srv = nullptr;
        int width = 0;
        int height = 0;

        void Release()
        {
            if (srv)
            {
                srv->Release();
                srv = nullptr;
            }
            width = 0;
            height = 0;
        }
    };

    TextureAsset g_texHero;
    TextureAsset g_texCover;
    TextureAsset g_texIcon;

    // Subtle atmospheric ember particles
    struct EmberParticle
    {
        float x = 0.0f; // normalized 0..1
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float radius = 1.5f;
        float alpha = 0.3f;
        float phase = 0.0f;
    };
    std::vector<EmberParticle> g_embers;

    void InitEmbers()
    {
        g_embers.clear();
        uint32_t seed = 0x52414232u;
        auto rnd = [&]() -> float
        {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<float>((seed >> 8) & 0xFFFFFFu) / static_cast<float>(0x1000000u);
        };
        for (int i = 0; i < 28; ++i)
        {
            EmberParticle e;
            e.x = rnd() * 0.92f;
            e.y = rnd();
            e.vx = 0.005f + rnd() * 0.014f;
            e.vy = -(0.015f + rnd() * 0.032f);
            e.radius = 1.0f + rnd() * 2.1f;
            e.alpha = 0.14f + rnd() * 0.34f;
            e.phase = rnd() * 6.28318f;
            g_embers.push_back(e);
        }
    }

    // =========================================================================
    // Color Tokens (Sumi Obsidian, Smoked Iron, Vermilion, Kintsugi Gold, Washi Ivory)
    // =========================================================================
    namespace Pal
    {
        constexpr ImVec4 Obsidian{0x09 / 255.f, 0x0B / 255.f, 0x0F / 255.f, 1.0f};
        constexpr ImVec4 Smoked{0x12 / 255.f, 0x15 / 255.f, 0x1C / 255.f, 0.92f};
        constexpr ImVec4 Hairline{1.0f, 1.0f, 1.0f, 0.085f};
        constexpr ImVec4 Ivory{0xF4 / 255.f, 0xF1 / 255.f, 0xEA / 255.f, 1.0f};
        constexpr ImVec4 Muted{0x9A / 255.f, 0x96 / 255.f, 0x8E / 255.f, 1.0f};
        constexpr ImVec4 Gold{0xD9 / 255.f, 0xAE / 255.f, 0x57 / 255.f, 1.0f};
        constexpr ImVec4 GoldBright{0xEE / 255.f, 0xC6 / 255.f, 0x6F / 255.f, 1.0f};
        constexpr ImVec4 Crimson{0xC6 / 255.f, 0x22 / 255.f, 0x29 / 255.f, 1.0f};
        constexpr ImVec4 CrimsonHover{0xE0 / 255.f, 0x30 / 255.f, 0x38 / 255.f, 1.0f};
        constexpr ImVec4 CrimsonDown{0x9D / 255.f, 0x18 / 255.f, 0x1E / 255.f, 1.0f};
        constexpr ImVec4 Green{0x47 / 255.f, 0xC9 / 255.f, 0x7A / 255.f, 1.0f};
        constexpr ImVec4 Red{0xEB / 255.f, 0x57 / 255.f, 0x57 / 255.f, 1.0f};
    } // namespace Pal

    ImU32 V4ToU32(const ImVec4 &v) { return ImGui::ColorConvertFloat4ToU32(v); }
    ImU32 V4Alpha(const ImVec4 &v, float a) { return ImGui::ColorConvertFloat4ToU32(ImVec4(v.x, v.y, v.z, a)); }

    // =========================================================================
    // String & IO Helpers
    // =========================================================================

    std::wstring Widen(const std::string &s)
    {
        if (s.empty())
            return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }

    std::string Narrow(const std::wstring &w)
    {
        if (w.empty())
            return {};
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }

    std::string PathUtf8(const fs::path &p) { return Narrow(p.wstring()); }

    std::string PsEscapeSingle(const std::string &s)
    {
        std::string out;
        out.reserve(s.size() + 4);
        for (char c : s)
        {
            if (c == '\'') out.push_back('\'');
            out.push_back(c);
        }
        return out;
    }

    std::wstring PsEscapeSingleW(const std::wstring &w)
    {
        std::wstring out;
        out.reserve(w.size() + 4);
        for (wchar_t c : w)
        {
            if (c == L'\'') out.push_back(L'\'');
            out.push_back(c);
        }
        return out;
    }

    std::string Trim(std::string s)
    {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t'))
            s.pop_back();
        size_t i = 0;
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
            ++i;
        return s.substr(i);
    }

    std::string Lower(std::string s)
    {
        for (char &ch : s)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    }

    bool WriteTextAtomic(const fs::path &p, const std::string &content)
    {
        std::error_code ec;
        if (p.has_parent_path())
            fs::create_directories(p.parent_path(), ec);
        fs::path tmp = p;
        tmp += L".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out.is_open())
                return false;
            out.write(content.data(), static_cast<std::streamsize>(content.size()));
            if (!out.good())
                return false;
        }
        if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            DeleteFileW(tmp.c_str());
            return false;
        }
        return true;
    }

    std::string ReadTextFile(const fs::path &p)
    {
        std::ifstream in(p, std::ios::binary);
        if (!in.is_open())
            return {};
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    std::string TimestampNow()
    {
        std::time_t t = std::time(nullptr);
        std::tm tmv{};
        localtime_s(&tmv, &t);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d",
                      tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                      tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
        return buf;
    }

    bool g_langId = true;
    const char *T(const char *id, const char *en) { return g_langId ? id : en; }

    void ApplyTheme(float scale)
    {
        ImGuiStyle &s = ImGui::GetStyle();
        s = ImGuiStyle();
        s.WindowPadding = ImVec2(0, 0);
        s.FramePadding = ImVec2(12.0f * scale, 7.0f * scale);
        s.CellPadding = ImVec2(10.0f * scale, 6.0f * scale);
        s.ItemSpacing = ImVec2(10.0f * scale, 8.0f * scale);
        s.ScrollbarSize = 8.0f * scale;
        s.ScrollbarRounding = 4.0f * scale;
        s.FrameRounding = 4.0f * scale;
        s.PopupRounding = 6.0f * scale;
        s.WindowBorderSize = 0.0f;
        s.ChildBorderSize = 0.0f;
        s.FrameBorderSize = 1.0f;
        s.PopupBorderSize = 1.0f;

        auto *c = s.Colors;
        c[ImGuiCol_Text] = Pal::Ivory;
        c[ImGuiCol_TextDisabled] = Pal::Muted;
        c[ImGuiCol_WindowBg] = Pal::Obsidian;
        c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_PopupBg] = ImVec4(0x10 / 255.f, 0x13 / 255.f, 0x1A / 255.f, 0.98f);
        c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.12f);
        c[ImGuiCol_FrameBg] = ImVec4(0x18 / 255.f, 0x1C / 255.f, 0x25 / 255.f, 0.90f);
        c[ImGuiCol_FrameBgHovered] = ImVec4(0x22 / 255.f, 0x27 / 255.f, 0x33 / 255.f, 0.95f);
        c[ImGuiCol_FrameBgActive] = ImVec4(0x29 / 255.f, 0x2F / 255.f, 0x3E / 255.f, 1.0f);
        c[ImGuiCol_Button] = ImVec4(0x19 / 255.f, 0x1D / 255.f, 0x26 / 255.f, 0.90f);
        c[ImGuiCol_ButtonHovered] = ImVec4(0x25 / 255.f, 0x2B / 255.f, 0x38 / 255.f, 0.96f);
        c[ImGuiCol_ButtonActive] = ImVec4(0x2F / 255.f, 0x36 / 255.f, 0x45 / 255.f, 1.0f);
        c[ImGuiCol_Header] = ImVec4(0xD9 / 255.f, 0xAE / 255.f, 0x57 / 255.f, 0.18f);
        c[ImGuiCol_HeaderHovered] = ImVec4(0xD9 / 255.f, 0xAE / 255.f, 0x57 / 255.f, 0.28f);
        c[ImGuiCol_HeaderActive] = ImVec4(0xD9 / 255.f, 0xAE / 255.f, 0x57 / 255.f, 0.36f);
        c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.16f);
        c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0xD9 / 255.f, 0xAE / 255.f, 0x57 / 255.f, 0.45f);
        c[ImGuiCol_ScrollbarGrabActive] = Pal::Gold;
        c[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.08f);
        c[ImGuiCol_TableHeaderBg] = ImVec4(1, 1, 1, 0.04f);
        c[ImGuiCol_TableBorderLight] = ImVec4(1, 1, 1, 0.06f);
        c[ImGuiCol_TableBorderStrong] = ImVec4(1, 1, 1, 0.10f);
        c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.02f);
    }

    // =========================================================================
    // basara2.ini & controls.ini Schema
    // =========================================================================

    struct IniKeyDefault
    {
        const char *key;
        const char *val;
    };

    constexpr std::array<IniKeyDefault, 66> kDefaultIni = {{
        {"aspect", "16:9"},
        {"true_widescreen_3d", "1"},
        {"keep_hud_43", "1"},
        {"half_pixel_bloom", "1"},
        {"cas_sharpen", "0.25"},
        {"anisotropy", "8"},
        {"fxaa", "0"},
        {"shade_boost", "0"},
        {"brightness", "50"},
        {"contrast", "50"},
        {"saturation", "50"},
        {"gamma", "50"},
        {"pause_on_menu", "1"},
        {"upscale", "2"},
        {"vsync", "1"},
        {"fullscreen", "1"},
        {"master_volume", "1"},
        {"bgm_volume", "1"},
        {"sfx_volume", "1"},
        {"rumble", "1"},
        {"p2_first_gamepad", "0"},
        {"stick_deadzone", "0.08"},
        {"stick_scale", "1"},
        {"auto_bug_capture", "0"},
        {"pine_enabled", "0"},
        {"pine_slot", "28011"},
        {"dump_textures", "0"},
        {"load_replacement_textures", "0"},
        {"pcsx2_gs", "0"},
        {"pcsx2_blending", "1"},
        {"pcsx2_tex_preload", "2"},
        {"pcsx2_dithering", "2"},
        {"pcsx2_round_sprite", "0"},
        {"pcsx2_align_sprite", "0"},
        {"pcsx2_merge_pp_sprite", "0"},
        {"pcsx2_trilinear_filter", "-1"},
        {"mouse_camera", "0"},
        {"mouse_sensitivity", "1"},
        {"mouse_invert_y", "0"},
        {"mods_enabled", "1"},
        {"subtitle_lang", "id"},
        {"log_audio_clips", "0"},
        {"post_preset", "0"},
        {"discord_rpc", "0"},
        {"present_filter", "1"},
        {"sprite_upscale", "0"},
        {"mipmaps_3d", "1"},
        {"ssao", "0"},
        {"hdr_bloom", "0"},
        {"tonemap", "0"},
        {"draw_distance", "0"},
        {"disable_motion_blur", "0"},
        {"ui_language", "id"},
        {"text_language", "id"},
        {"log_untranslated_strings", "0"},
        {"camera_fov", "100"},
        {"rumble_strength", "100"},
        {"fmv_blur_sidebars", "1"},
        {"fast_forward", "0"},
        {"fast_forward_speed", "2"},
        {"depth_fog", "0"},
        {"rim_light", "0"},
        {"water_contact_fx", "0"},
        {"vfx_bloom_boost", "0"},
        {"fix_z_fighting", "0"},
        {"frame_pacing", "1"},
    }};

    struct BasaraIni
    {
        std::map<std::string, std::string> kv;
        std::vector<std::string> extraOrder;

        void ResetDefaults()
        {
            kv.clear();
            extraOrder.clear();
            for (const auto &d : kDefaultIni)
                kv[d.key] = d.val;
        }

        void Load(const fs::path &path)
        {
            ResetDefaults();
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open())
                return;
            std::string line;
            while (std::getline(in, line))
            {
                const size_t hash = line.find_first_of("#;");
                if (hash != std::string::npos)
                    line = line.substr(0, hash);
                line = Trim(line);
                if (line.empty() || line.front() == '[')
                    continue;
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                const std::string k = Lower(Trim(line.substr(0, eq)));
                const std::string v = Trim(line.substr(eq + 1));
                if (kv.find(k) == kv.end())
                    extraOrder.push_back(k);
                kv[k] = v;
            }
        }

        bool Save(const fs::path &path) const
        {
            std::ostringstream out;
            out << "[Settings]\n";
            std::set<std::string> written;
            for (const auto &d : kDefaultIni)
            {
                auto it = kv.find(d.key);
                if (it != kv.end())
                {
                    out << d.key << "=" << it->second << "\n";
                    written.insert(d.key);
                }
            }
            for (const auto &k : extraOrder)
            {
                if (written.count(k))
                    continue;
                auto it = kv.find(k);
                if (it != kv.end())
                {
                    out << k << "=" << it->second << "\n";
                    written.insert(k);
                }
            }
            for (const auto &[k, v] : kv)
            {
                if (!written.count(k))
                    out << k << "=" << v << "\n";
            }
            return WriteTextAtomic(path, out.str());
        }

        std::string Get(const std::string &k, const std::string &def = "") const
        {
            auto it = kv.find(k);
            return it == kv.end() ? def : it->second;
        }

        bool Flag(const std::string &k, bool def = false) const
        {
            const std::string v = Lower(Get(k, def ? "1" : "0"));
            if (v == "1" || v == "true" || v == "on" || v == "yes")
                return true;
            if (v == "0" || v == "false" || v == "off" || v == "no")
                return false;
            return def;
        }

        int Int(const std::string &k, int def = 0) const
        {
            const std::string v = Get(k);
            if (v.empty())
                return def;
            char *end = nullptr;
            const long r = std::strtol(v.c_str(), &end, 10);
            return (end != v.c_str()) ? static_cast<int>(r) : def;
        }

        float Float(const std::string &k, float def = 0.0f) const
        {
            const std::string v = Get(k);
            if (v.empty())
                return def;
            char *end = nullptr;
            const float r = std::strtof(v.c_str(), &end);
            return (end != v.c_str()) ? r : def;
        }

        void Set(const std::string &k, const std::string &v) { kv[k] = v; }
        void SetBool(const std::string &k, bool b) { kv[k] = b ? "1" : "0"; }
        void SetInt(const std::string &k, int n) { kv[k] = std::to_string(n); }
        void SetFloat(const std::string &k, float f, int decimals = 2)
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.*f", decimals, f);
            std::string s(buf);
            if (s.find('.') != std::string::npos)
            {
                while (!s.empty() && s.back() == '0')
                    s.pop_back();
                if (!s.empty() && s.back() == '.')
                    s.pop_back();
            }
            kv[k] = s;
        }
    };

    struct ActionMeta
    {
        const char *key;
        const char *labelId;
        const char *labelEn;
        uint16_t padMask;
        bool isButton;
    };

    constexpr std::array<ActionMeta, 24> kControlActions = {{
        {"up", "D-Pad Atas", "D-Pad Up", 0x0010u, true},
        {"down", "D-Pad Bawah", "D-Pad Down", 0x0040u, true},
        {"left", "D-Pad Kiri", "D-Pad Left", 0x0080u, true},
        {"right", "D-Pad Kanan", "D-Pad Right", 0x0020u, true},
        {"cross", "Silang (Lompat / OK)", "Cross (Jump / Confirm)", 0x4000u, true},
        {"circle", "Lingkaran (Basara / Batal)", "Circle (Basara / Cancel)", 0x2000u, true},
        {"square", "Kotak (Serangan Biasa)", "Square (Normal Attack)", 0x8000u, true},
        {"triangle", "Segitiga (Jurus)", "Triangle (Special Art)", 0x1000u, true},
        {"l1", "L1 (Tangkis / Reset Kamera)", "L1 (Guard / Reset Camera)", 0x0400u, true},
        {"r1", "R1 (Skill Khusus / Dash)", "R1 (Personal Skill / Dash)", 0x0800u, true},
        {"l2", "L2 (Sengoku Drive)", "L2 (Sengoku Drive)", 0x0100u, true},
        {"r2", "R2 (Hindar / Ejek)", "R2 (Evade / Taunt)", 0x0200u, true},
        {"start", "Start (Pause)", "Start (Pause)", 0x0008u, true},
        {"select", "Select (Peta)", "Select (Map)", 0x0001u, true},
        {"l3", "L3 (Analog Kiri)", "L3 (Left Stick)", 0x0002u, true},
        {"r3", "R3 (Analog Kanan)", "R3 (Right Stick)", 0x0004u, true},
        {"ls_up", "Analog Kiri Atas (Gerak)", "Left Stick Up (Move)", 0u, false},
        {"ls_down", "Analog Kiri Bawah (Gerak)", "Left Stick Down (Move)", 0u, false},
        {"ls_left", "Analog Kiri Kiri (Gerak)", "Left Stick Left (Move)", 0u, false},
        {"ls_right", "Analog Kiri Kanan (Gerak)", "Left Stick Right (Move)", 0u, false},
        {"rs_up", "Analog Kanan Atas (Kamera)", "Right Stick Up (Camera)", 0u, false},
        {"rs_down", "Analog Kanan Bawah (Kamera)", "Right Stick Down (Camera)", 0u, false},
        {"rs_left", "Analog Kanan Kiri (Kamera)", "Right Stick Left (Camera)", 0u, false},
        {"rs_right", "Analog Kanan Kanan (Kamera)", "Right Stick Right (Camera)", 0u, false},
    }};

    struct Binding
    {
        int primary = 0;
        int secondary = 0;
        int pad = 0;
    };

    constexpr std::array<Binding, 24> kDefaultBindings = {{
        {265, 87, 1}, {264, 83, 3}, {263, 65, 4}, {262, 68, 2},
        {88, 32, 7}, {67, 256, 6}, {90, 320, 8}, {86, 321, 5},
        {81, 0, 9}, {69, 0, 11}, {340, 0, 10}, {344, 0, 12},
        {257, 0, 15}, {258, 0, 13}, {0, 0, 16}, {0, 0, 17},
        {87, 0, 0}, {83, 0, 0}, {65, 0, 0}, {68, 0, 0},
        {73, 0, 0}, {75, 0, 0}, {74, 0, 0}, {76, 0, 0},
    }};

    constexpr std::array<Binding, 24> kWasdModernBindings = {{
        {265, 0, 1}, {264, 0, 3}, {263, 0, 4}, {262, 0, 2},
        {32, 75, 7}, {76, 256, 6}, {74, 0, 8}, {73, 0, 5},
        {81, 0, 9}, {69, 0, 11}, {85, 0, 10}, {79, 0, 12},
        {257, 0, 15}, {258, 0, 13}, {0, 0, 16}, {0, 0, 17},
        {87, 0, 0}, {83, 0, 0}, {65, 0, 0}, {68, 0, 0},
        {265, 0, 0}, {264, 0, 0}, {263, 0, 0}, {262, 0, 0},
    }};

    constexpr std::array<Binding, 24> kPcMouseBindings = {{
        {265, 0, 1}, {264, 0, 3}, {263, 0, 4}, {262, 0, 2},
        {32, 88, 7}, {69, 256, 6}, {-1, 90, 8}, {-2, 86, 5},
        {81, -4, 9}, {340, -5, 11}, {82, 0, 10}, {70, 0, 12},
        {257, 0, 15}, {258, 0, 13}, {0, 0, 16}, {0, 0, 17},
        {87, 0, 0}, {83, 0, 0}, {65, 0, 0}, {68, 0, 0},
        {73, 0, 0}, {75, 0, 0}, {74, 0, 0}, {76, 0, 0},
    }};

    struct ControlsIni
    {
        std::array<Binding, 24> bindings = kDefaultBindings;
        bool holdMashEnabled = false;
        uint16_t holdMashMask = 0u;
        int holdMashHz = 15;
        int holdMashDelayMs = 150;

        void ResetDefaults()
        {
            bindings = kDefaultBindings;
            holdMashEnabled = false;
            holdMashMask = 0u;
            holdMashHz = 15;
            holdMashDelayMs = 150;
        }

        void ApplyWasdPreset() { bindings = kWasdModernBindings; }
        void ApplyPcMousePreset() { bindings = kPcMouseBindings; }

        void Load(const fs::path &path)
        {
            ResetDefaults();
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open())
                return;
            std::string line;
            while (std::getline(in, line))
            {
                const size_t hash = line.find_first_of("#;");
                if (hash != std::string::npos)
                    line = line.substr(0, hash);
                line = Trim(line);
                if (line.empty() || line.front() == '[')
                    continue;
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                const std::string k = Lower(Trim(line.substr(0, eq)));
                const std::string v = Trim(line.substr(eq + 1));
                if (k == "hold_mash_enabled")
                {
                    const std::string lv = Lower(v);
                    holdMashEnabled = (lv == "1" || lv == "true" || lv == "on" || lv == "yes");
                }
                else if (k == "hold_mash_mask")
                    holdMashMask = static_cast<uint16_t>(std::strtoul(v.c_str(), nullptr, 0));
                else if (k == "hold_mash_hz")
                    holdMashHz = std::clamp(std::atoi(v.c_str()), 8, 20);
                else if (k == "hold_mash_delay_ms")
                    holdMashDelayMs = std::clamp(std::atoi(v.c_str()), 50, 400);
                else
                {
                    for (size_t i = 0; i < kControlActions.size(); ++i)
                    {
                        if (k == kControlActions[i].key)
                        {
                            int a = 0, b = 0, c = 0;
                            if (std::sscanf(v.c_str(), "%d,%d,%d", &a, &b, &c) >= 1)
                            {
                                bindings[i].primary = std::clamp(a, -7, 512);
                                bindings[i].secondary = std::clamp(b, -7, 512);
                                bindings[i].pad = std::clamp(c, 0, 17);
                            }
                            break;
                        }
                    }
                }
            }
        }

        bool Save(const fs::path &path) const
        {
            std::ostringstream out;
            out << "[Bindings]\n";
            for (size_t i = 0; i < kControlActions.size(); ++i)
            {
                out << kControlActions[i].key << "="
                    << bindings[i].primary << ","
                    << bindings[i].secondary << ","
                    << bindings[i].pad << "\n";
            }
            out << "\n[Accessibility]\n";
            out << "hold_mash_enabled=" << (holdMashEnabled ? 1 : 0) << "\n";
            out << "hold_mash_mask=" << static_cast<unsigned>(holdMashMask) << "\n";
            out << "hold_mash_hz=" << holdMashHz << "\n";
            out << "hold_mash_delay_ms=" << holdMashDelayMs << "\n";
            return WriteTextAtomic(path, out.str());
        }
    };

    std::string RaylibKeyName(int key)
    {
        switch (key)
        {
        case -1: return "Mouse1";
        case -2: return "Mouse2";
        case -3: return "Mouse3";
        case -4: return "Mouse4";
        case -5: return "Mouse5";
        case -6: return "WheelUp";
        case -7: return "WheelDown";
        default: break;
        }
        if (key <= 0) return "---";
        if (key >= 65 && key <= 90) return std::string(1, static_cast<char>(key));
        if (key >= 48 && key <= 57) return std::string(1, static_cast<char>(key));
        switch (key)
        {
        case 32: return "Space";
        case 39: return "'";
        case 44: return ",";
        case 45: return "-";
        case 46: return ".";
        case 47: return "/";
        case 59: return ";";
        case 61: return "=";
        case 91: return "[";
        case 92: return "\\";
        case 93: return "]";
        case 96: return "`";
        case 256: return "Esc";
        case 257: return "Enter";
        case 258: return "Tab";
        case 259: return "Backspace";
        case 260: return "Insert";
        case 261: return "Delete";
        case 262: return "Right";
        case 263: return "Left";
        case 264: return "Down";
        case 265: return "Up";
        case 266: return "PageUp";
        case 267: return "PageDown";
        case 268: return "Home";
        case 269: return "End";
        case 290: return "F1"; case 291: return "F2"; case 292: return "F3"; case 293: return "F4";
        case 294: return "F5"; case 295: return "F6"; case 296: return "F7"; case 297: return "F8";
        case 298: return "F9"; case 299: return "F10"; case 300: return "F11"; case 301: return "F12";
        case 320: return "KP0"; case 321: return "KP1"; case 322: return "KP2"; case 323: return "KP3";
        case 324: return "KP4"; case 325: return "KP5"; case 326: return "KP6"; case 327: return "KP7";
        case 328: return "KP8"; case 329: return "KP9";
        case 330: return "KP."; case 331: return "KP/"; case 332: return "KP*";
        case 333: return "KP-"; case 334: return "KP+"; case 335: return "KPEnter";
        case 340: return "LShift"; case 341: return "LCtrl"; case 342: return "LAlt";
        case 344: return "RShift"; case 345: return "RCtrl"; case 346: return "RAlt";
        default: return "Key#" + std::to_string(key);
        }
    }

    std::string PadButtonName(int btn)
    {
        switch (btn)
        {
        case 0: return "---";
        case 1: return "D-Up"; case 2: return "D-Right"; case 3: return "D-Down"; case 4: return "D-Left";
        case 5: return "Triangle / Y"; case 6: return "Circle / B"; case 7: return "Cross / A"; case 8: return "Square / X";
        case 9: return "L1 / LB"; case 10: return "L2 / LT"; case 11: return "R1 / RB"; case 12: return "R2 / RT";
        case 13: return "Select / Back"; case 14: return "Guide"; case 15: return "Start";
        case 16: return "L3 / LS"; case 17: return "R3 / RS";
        default: return "Pad#" + std::to_string(btn);
        }
    }

    int ImGuiKeyToRaylibKey(ImGuiKey k)
    {
        if (k >= ImGuiKey_A && k <= ImGuiKey_Z) return 65 + (k - ImGuiKey_A);
        if (k >= ImGuiKey_0 && k <= ImGuiKey_9) return 48 + (k - ImGuiKey_0);
        if (k >= ImGuiKey_F1 && k <= ImGuiKey_F12) return 290 + (k - ImGuiKey_F1);
        if (k >= ImGuiKey_Keypad0 && k <= ImGuiKey_Keypad9) return 320 + (k - ImGuiKey_Keypad0);
        switch (k)
        {
        case ImGuiKey_Space: return 32;
        case ImGuiKey_Apostrophe: return 39;
        case ImGuiKey_Comma: return 44;
        case ImGuiKey_Minus: return 45;
        case ImGuiKey_Period: return 46;
        case ImGuiKey_Slash: return 47;
        case ImGuiKey_Semicolon: return 59;
        case ImGuiKey_Equal: return 61;
        case ImGuiKey_LeftBracket: return 91;
        case ImGuiKey_Backslash: return 92;
        case ImGuiKey_RightBracket: return 93;
        case ImGuiKey_GraveAccent: return 96;
        case ImGuiKey_Escape: return 256;
        case ImGuiKey_Enter: return 257;
        case ImGuiKey_Tab: return 258;
        case ImGuiKey_Backspace: return 259;
        case ImGuiKey_Insert: return 260;
        case ImGuiKey_Delete: return 261;
        case ImGuiKey_RightArrow: return 262;
        case ImGuiKey_LeftArrow: return 263;
        case ImGuiKey_DownArrow: return 264;
        case ImGuiKey_UpArrow: return 265;
        case ImGuiKey_PageUp: return 266;
        case ImGuiKey_PageDown: return 267;
        case ImGuiKey_Home: return 268;
        case ImGuiKey_End: return 269;
        case ImGuiKey_KeypadDecimal: return 330;
        case ImGuiKey_KeypadDivide: return 331;
        case ImGuiKey_KeypadMultiply: return 332;
        case ImGuiKey_KeypadSubtract: return 333;
        case ImGuiKey_KeypadAdd: return 334;
        case ImGuiKey_KeypadEnter: return 335;
        case ImGuiKey_LeftShift: return 340;
        case ImGuiKey_LeftCtrl: return 341;
        case ImGuiKey_LeftAlt: return 342;
        case ImGuiKey_RightShift: return 344;
        case ImGuiKey_RightCtrl: return 345;
        case ImGuiKey_RightAlt: return 346;
        default: return 0;
        }
    }

    // =========================================================================
    // Crypto, Paths & PS2 MemCard Importer
    // =========================================================================

    bool ComputeFileSha256(const fs::path &filePath, std::string &hexOut)
    {
        hexOut.clear();
        std::ifstream in(filePath, std::ios::binary);
        if (!in.is_open())
            return false;

        BCRYPT_ALG_HANDLE hAlg = nullptr;
        BCRYPT_HASH_HANDLE hHash = nullptr;
        if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
            return false;

        DWORD objLen = 0, resLen = 0;
        BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &resLen, 0);
        std::vector<UCHAR> hashObj(objLen);
        bool ok = false;

        if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), objLen, nullptr, 0, 0) == 0)
        {
            std::vector<char> buf(65536);
            while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0)
            {
                const ULONG got = static_cast<ULONG>(in.gcount());
                if (got > 0 && BCryptHashData(hHash, reinterpret_cast<PUCHAR>(buf.data()), got, 0) != 0)
                    goto cleanup;
            }
            UCHAR digest[32]{};
            if (BCryptFinishHash(hHash, digest, sizeof(digest), 0) == 0)
            {
                static constexpr char kHex[] = "0123456789abcdef";
                hexOut.reserve(64);
                for (UCHAR b : digest)
                {
                    hexOut.push_back(kHex[(b >> 4) & 0xF]);
                    hexOut.push_back(kHex[b & 0xF]);
                }
                ok = true;
            }
        }
    cleanup:
        if (hHash) BCryptDestroyHash(hHash);
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return ok;
    }

    fs::path DetectRootDir()
    {
        wchar_t exeBuf[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
        fs::path p = fs::path(exeBuf).parent_path();
        if (fs::exists(p / "00_GAME_DUMP") || fs::exists(p / "03_BUILD") || fs::exists(p / "basara2.ini") ||
            fs::exists(p / "bin" / "ps2EntryRunner.exe") || fs::exists(p / "ps2EntryRunner.exe") ||
            fs::exists(p / "translations") || fs::exists(p / "mods"))
            return p;
        fs::path cur = p;
        for (int i = 0; i < 4; ++i)
        {
            if (fs::exists(cur / "00_GAME_DUMP") || fs::exists(cur / "03_BUILD"))
                return cur;
            if (!cur.has_parent_path()) break;
            cur = cur.parent_path();
        }
        return !p.empty() ? p : fs::current_path();
    }

    fs::path FindRunnerExe(const fs::path &root, const fs::path &custom = {})
    {
        std::error_code ec;
        if (!custom.empty() && fs::is_regular_file(custom, ec)) return custom;
        if (const wchar_t *envP = _wgetenv(L"BASARA_RUNNER_EXE"); envP && *envP && fs::is_regular_file(envP, ec))
            return fs::path(envP);
        const fs::path cands[] = {
            root / "ps2EntryRunner.exe",
            root / "bin" / "ps2EntryRunner.exe",
            root / "03_BUILD" / "PS2Recomp" / "ps2xRuntime" / "RelWithDebInfo" / "ps2EntryRunner.exe",
            root / "03_BUILD" / "PS2Recomp" / "ps2xRuntime" / "Release" / "ps2EntryRunner.exe",
            root / "03_BUILD" / "PS2Recomp" / "ps2xRuntime" / "ps2EntryRunner.exe",
            root / "build" / "ps2xRuntime" / "RelWithDebInfo" / "ps2EntryRunner.exe",
            root / "build" / "ps2xRuntime" / "Release" / "ps2EntryRunner.exe",
        };
        for (const auto &c : cands)
            if (fs::is_regular_file(c, ec)) return c;
        return {};
    }

    bool IsIsoFilePath(const fs::path &p)
    {
        if (p.empty()) return false;
        std::string ext = p.extension().string();
        for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return ext == ".iso";
    }

    fs::path FindElfPath(const fs::path &root, const fs::path &custom = {})
    {
        std::error_code ec;
        if (!custom.empty() && fs::is_regular_file(custom, ec)) return custom;
        if (const wchar_t *envP = _wgetenv(L"BASARA_ELF_PATH"); envP && *envP && fs::is_regular_file(envP, ec))
            return fs::path(envP);
        const fs::path cands[] = {
            root / "00_GAME_DUMP" / "extracted" / "SLPM_668.48",
            root / "02_EXTRACTED" / "SLPM_668.48",
            root / "extracted" / "SLPM_668.48",
            root / "game" / "SLPM_668.48",
            root / "SLPM_668.48",
            root / "03_BUILD" / "PS2Recomp" / "ps2xRuntime" / "RelWithDebInfo" / "SLPM_668.48",
        };
        for (const auto &c : cands)
            if (fs::is_regular_file(c, ec)) return c;
        const fs::path isoDirs[] = {
            root / "00_GAME_DUMP",
            root / "game",
            root,
        };
        for (const auto &d : isoDirs)
        {
            if (!fs::is_directory(d, ec)) continue;
            for (const auto &ent : fs::directory_iterator(d, ec))
            {
                if (ent.is_regular_file(ec) && IsIsoFilePath(ent.path()))
                    return ent.path();
            }
        }
        return {};
    }

    fs::path GetSystemFontsDir()
    {
        wchar_t buf[MAX_PATH]{};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_FONTS, nullptr, SHGFP_TYPE_CURRENT, buf)) && buf[0])
            return fs::path(buf);
        if (GetWindowsDirectoryW(buf, MAX_PATH) > 0)
            return fs::path(buf) / L"Fonts";
        return fs::path(L"C:\\Windows\\Fonts");
    }

    struct Ps2McImporter
    {
        static uint16_t U16(const uint8_t *p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
        static uint32_t U32(const uint8_t *p)
        {
            return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
        }

        static bool ExtractSaveDir(const fs::path &mcdPath, const fs::path &destMc0Root,
                                   const std::string &targetSaveDir, std::string &summaryOut)
        {
            std::ifstream in(mcdPath, std::ios::binary | std::ios::ate);
            if (!in.is_open()) { summaryOut = T("Gagal membuka file .ps2", "Failed to open .ps2 file"); return false; }
            const std::streamsize sz = in.tellg();
            in.seekg(0, std::ios::beg);
            if (sz < 0xD0) { summaryOut = T("Ukuran file .ps2 tidak valid", "Invalid .ps2 file size"); return false; }
            std::vector<uint8_t> data(static_cast<size_t>(sz));
            in.read(reinterpret_cast<char *>(data.data()), sz);

            static constexpr const char kMagic[] = "Sony PS2 Memory Card Format ";
            if (std::memcmp(data.data(), kMagic, sizeof(kMagic) - 1) != 0)
            {
                summaryOut = T("Format file bukan Memory Card PS2", "Invalid PS2 Memory Card file");
                return false;
            }
            const uint16_t pageLen = U16(&data[0x28]);
            const uint16_t pagesPerCluster = U16(&data[0x2A]);
            const uint32_t allocOffset = U32(&data[0x34]);
            const uint32_t rootCluster = U32(&data[0x3C]);
            constexpr uint32_t kSpare = 16;
            const size_t stride = size_t(pageLen + kSpare) * pagesPerCluster;
            if (!pageLen || !pagesPerCluster || !stride) { summaryOut = "Invalid geometry"; return false; }

            auto readCluster = [&](uint32_t absCl) -> std::vector<uint8_t>
            {
                std::vector<uint8_t> out;
                const size_t base = size_t(absCl) * stride;
                if (base + stride > data.size()) return out;
                out.reserve(size_t(pageLen) * pagesPerCluster);
                for (uint16_t p = 0; p < pagesPerCluster; ++p)
                {
                    const size_t po = base + size_t(p) * (pageLen + kSpare);
                    out.insert(out.end(), data.begin() + po, data.begin() + po + pageLen);
                }
                return out;
            };

            std::vector<uint32_t> fatClusters;
            for (int i = 0; i < 32; ++i)
            {
                const uint32_t ifc = U32(&data[0x50 + i * 4]);
                if (ifc != 0xFFFFFFFFu && ifc != 0u)
                {
                    auto c = readCluster(ifc);
                    for (size_t off = 0; off + 4 <= c.size(); off += 4)
                        fatClusters.push_back(U32(&c[off]));
                }
            }
            std::vector<uint32_t> fat;
            for (uint32_t fc : fatClusters)
            {
                if (fc != 0xFFFFFFFFu)
                {
                    auto c = readCluster(fc);
                    for (size_t off = 0; off + 4 <= c.size(); off += 4)
                        fat.push_back(U32(&c[off]));
                }
            }

            auto readChain = [&](uint32_t startCl, size_t maxBytes) -> std::vector<uint8_t>
            {
                std::vector<uint8_t> out;
                std::set<uint32_t> seen;
                uint32_t cl = startCl;
                while (cl != 0xFFFFFFFFu && (cl & 0x80000000u) == 0u)
                {
                    if (!seen.insert(cl).second || cl >= fat.size()) break;
                    auto c = readCluster(allocOffset + cl);
                    out.insert(out.end(), c.begin(), c.end());
                    if (maxBytes != size_t(-1) && out.size() >= maxBytes) { out.resize(maxBytes); break; }
                    const uint32_t nxt = fat[cl];
                    if (nxt == 0xFFFFFFFFu) break;
                    cl = nxt & 0x7FFFFFFFu;
                }
                if (maxBytes != size_t(-1) && out.size() > maxBytes) out.resize(maxBytes);
                return out;
            };

            struct DirEnt { uint16_t mode = 0; uint32_t length = 0; uint32_t cluster = 0; std::string name; };
            auto parseDir = [&](uint32_t startCl, int32_t entryCount) -> std::vector<DirEnt>
            {
                const size_t want = (entryCount >= 0) ? size_t(entryCount) * 512u : size_t(-1);
                auto raw = readChain(startCl, want);
                std::vector<DirEnt> ents;
                for (size_t off = 0; off + 512 <= raw.size(); off += 512)
                {
                    const uint8_t *e = &raw[off];
                    const uint16_t mode = U16(e);
                    if ((mode & 0x8000u) == 0u) continue;
                    DirEnt de{mode, U32(e + 4), U32(e + 0x10), {}};
                    const char *nm = reinterpret_cast<const char *>(e + 0x40);
                    de.name.assign(nm, strnlen(nm, 32));
                    ents.push_back(std::move(de));
                }
                return ents;
            };

            auto rootEnts = parseDir(rootCluster, -1);
            const DirEnt *found = nullptr;
            for (const auto &de : rootEnts)
                if ((de.mode & 0x0020u) && de.name == targetSaveDir) { found = &de; break; }
            if (!found)
                for (const auto &de : rootEnts)
                    if ((de.mode & 0x0020u) && de.name.rfind("BISLPM-66848", 0) == 0) { found = &de; break; }
            if (!found)
            {
                summaryOut = T("Data save Basara 2 tidak ada di file .ps2 ini", "No Basara 2 save found in this .ps2 file");
                return false;
            }

            std::error_code ec;
            const fs::path outDir = destMc0Root / found->name;
            if (fs::exists(outDir, ec) && !fs::is_empty(outDir, ec))
            {
                fs::copy(outDir, destMc0Root / (found->name + ".bak_" + TimestampNow()),
                         fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            }
            fs::create_directories(outDir, ec);

            auto subEnts = parseDir(found->cluster, int32_t(found->length));
            int fileCount = 0;
            for (const auto &se : subEnts)
            {
                if (se.name == "." || se.name == ".." || !(se.mode & 0x0010u)) continue;
                auto blob = readChain(se.cluster, se.length);
                std::ofstream fout(outDir / se.name, std::ios::binary | std::ios::trunc);
                if (!fout.is_open()) continue;
                fout.write(reinterpret_cast<const char *>(blob.data()), std::streamsize(blob.size()));
                ++fileCount;
            }
            summaryOut = std::string(T("Impor selesai: ", "Imported ")) + std::to_string(fileCount) +
                         T(" file ke mc0/", " files to mc0/") + found->name;
            return fileCount > 0;
        }
    };

    // =========================================================================
    // Direct3D 11 & WIC Resource Helpers
    // =========================================================================

    void CreateRenderTarget()
    {
        ID3D11Texture2D *pBackBuffer = nullptr;
        if (SUCCEEDED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer))) && pBackBuffer)
        {
            g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
            pBackBuffer->Release();
        }
    }

    void CleanupRenderTarget()
    {
        if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
    }

    bool CreateDeviceD3D(HWND hWnd)
    {
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 2;
        sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.BufferDesc.RefreshRate.Numerator = 60;
        sd.BufferDesc.RefreshRate.Denominator = 1;
        sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hWnd;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        D3D_FEATURE_LEVEL featureLevel{};
        const D3D_FEATURE_LEVEL levels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            levels, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
            &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
        if (hr == DXGI_ERROR_UNSUPPORTED)
        {
            hr = D3D11CreateDeviceAndSwapChain(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                levels, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
                &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
        }
        if (FAILED(hr)) return false;
        CreateRenderTarget();
        return true;
    }

    void CleanupDeviceD3D()
    {
        CleanupRenderTarget();
        if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
        if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
        if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
    }

    bool LoadTextureFromWicDecoder(IWICImagingFactory *wic, IWICBitmapDecoder *dec, TextureAsset &out)
    {
        out.Release();
        IWICBitmapFrameDecode *frame = nullptr;
        IWICFormatConverter *conv = nullptr;
        bool ok = false;
        UINT w = 0, h = 0;

        if (FAILED(dec->GetFrame(0, &frame)) || !frame) goto done;
        if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) goto done;
        if (FAILED(wic->CreateFormatConverter(&conv)) || !conv) goto done;
        if (FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            goto done;

        {
            std::vector<uint8_t> pixels(size_t(w) * h * 4u);
            if (FAILED(conv->CopyPixels(nullptr, w * 4u, UINT(pixels.size()), pixels.data()))) goto done;

            D3D11_TEXTURE2D_DESC td{};
            td.Width = w;
            td.Height = h;
            td.MipLevels = 0;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

            ID3D11Texture2D *tex = nullptr;
            if (FAILED(g_pd3dDevice->CreateTexture2D(&td, nullptr, &tex)) || !tex) goto done;
            g_pd3dDeviceContext->UpdateSubresource(tex, 0, nullptr, pixels.data(), w * 4u, 0);

            D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
            srvd.Format = td.Format;
            srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvd.Texture2D.MipLevels = UINT(-1);
            if (SUCCEEDED(g_pd3dDevice->CreateShaderResourceView(tex, &srvd, &out.srv)) && out.srv)
            {
                g_pd3dDeviceContext->GenerateMips(out.srv);
                out.width = int(w);
                out.height = int(h);
                ok = true;
            }
            tex->Release();
        }
    done:
        if (conv) conv->Release();
        if (frame) frame->Release();
        return ok;
    }

    bool LoadTextureAsset(int resId, const fs::path &fallbackFile, TextureAsset &out)
    {
        IWICImagingFactory *wic = nullptr;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || !wic)
            return false;
        bool ok = false;
        HMODULE mod = GetModuleHandleW(nullptr);
        if (HRSRC hrsrc = FindResourceW(mod, MAKEINTRESOURCEW(resId), RT_RCDATA))
        {
            if (HGLOBAL hmem = LoadResource(mod, hrsrc))
            {
                void *ptr = LockResource(hmem);
                DWORD sz = SizeofResource(mod, hrsrc);
                if (ptr && sz > 0)
                {
                    IWICStream *stream = nullptr;
                    IWICBitmapDecoder *dec = nullptr;
                    if (SUCCEEDED(wic->CreateStream(&stream)) && stream &&
                        SUCCEEDED(stream->InitializeFromMemory(reinterpret_cast<WICInProcPointer>(ptr), sz)) &&
                        SUCCEEDED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &dec)) && dec)
                    {
                        ok = LoadTextureFromWicDecoder(wic, dec, out);
                    }
                    if (dec) dec->Release();
                    if (stream) stream->Release();
                }
            }
        }
        if (!ok && fs::is_regular_file(fallbackFile))
        {
            IWICBitmapDecoder *dec = nullptr;
            if (SUCCEEDED(wic->CreateDecoderFromFilename(fallbackFile.c_str(), nullptr, GENERIC_READ,
                                                         WICDecodeMetadataCacheOnDemand, &dec)) && dec)
            {
                ok = LoadTextureFromWicDecoder(wic, dec, out);
            }
            if (dec) dec->Release();
        }
        wic->Release();
        return ok;
    }

    bool SaveBackbufferPng(const fs::path &outPath)
    {
        if (!g_pSwapChain || !g_pd3dDevice || !g_pd3dDeviceContext) return false;
        ID3D11Texture2D *backBuf = nullptr;
        if (FAILED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf))) || !backBuf) return false;

        D3D11_TEXTURE2D_DESC desc{};
        backBuf->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;

        ID3D11Texture2D *staging = nullptr;
        bool ok = false;
        if (SUCCEEDED(g_pd3dDevice->CreateTexture2D(&desc, nullptr, &staging)) && staging)
        {
            g_pd3dDeviceContext->CopyResource(staging, backBuf);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(g_pd3dDeviceContext->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
            {
                std::vector<uint8_t> tight(size_t(desc.Width) * desc.Height * 4u);
                for (UINT y = 0; y < desc.Height; ++y)
                {
                    const uint8_t *srcRow = reinterpret_cast<const uint8_t *>(mapped.pData) + size_t(y) * mapped.RowPitch;
                    uint8_t *dstRow = tight.data() + size_t(y) * desc.Width * 4u;
                    std::memcpy(dstRow, srcRow, desc.Width * 4u);
                    for (UINT x = 0; x < desc.Width; ++x)
                        dstRow[x * 4u + 3u] = 255u;
                }
                g_pd3dDeviceContext->Unmap(staging, 0);

                IWICImagingFactory *wic = nullptr;
                if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) && wic)
                {
                    std::error_code ec;
                    if (outPath.has_parent_path()) fs::create_directories(outPath.parent_path(), ec);
                    IWICStream *stream = nullptr;
                    IWICBitmapEncoder *enc = nullptr;
                    IWICBitmapFrameEncode *frame = nullptr;
                    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
                    if (SUCCEEDED(wic->CreateStream(&stream)) && stream &&
                        SUCCEEDED(stream->InitializeFromFilename(outPath.c_str(), GENERIC_WRITE)) &&
                        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && enc &&
                        SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) &&
                        SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && frame &&
                        SUCCEEDED(frame->Initialize(nullptr)) &&
                        SUCCEEDED(frame->SetSize(desc.Width, desc.Height)) &&
                        SUCCEEDED(frame->SetPixelFormat(&pf)) &&
                        SUCCEEDED(frame->WritePixels(desc.Height, desc.Width * 4u, UINT(tight.size()), tight.data())) &&
                        SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit()))
                    {
                        ok = true;
                    }
                    if (frame) frame->Release();
                    if (enc) enc->Release();
                    if (stream) stream->Release();
                    wic->Release();
                }
            }
            staging->Release();
        }
        backBuf->Release();
        return ok;
    }

    // =========================================================================
    // Application State
    // =========================================================================

    struct SaveFileRow { std::string name; uint64_t sizeBytes = 0; std::string modified; };
    struct ModEntryRow { std::string folder; std::string name; std::string meta; bool enabled = true; };

    struct LauncherApp
    {
        fs::path root, dataRoot, iniPath, controlsPath, prefsPath, logPath, runnerExe, elfPath;
        fs::path customRunnerExe, customElfPath;
        BasaraIni ini;
        ControlsIni controls;

        int activeTab = 0;      // 0=Main, 1=Pengaturan, 2=Kontrol, 3=Save Data, 4=Diagnostik
        int settingsCat = 0;    // 0=Layar, 1=Visual, 2=Audio, 3=Lanjutan
        bool safeMode = false;
        bool showDebugConsole = false;

        double ramGb = 8.0;
        int cpuCores = 4;
        std::string gpuName = "Unknown GPU";
        uint64_t dedicatedVramMb = 0;
        bool isIntegratedGpu = false;

        bool padConnected[4]{};
        int connectedPads = 0;
        double lastPadPollSec = -10.0;

        int rebindAction = -1;
        int rebindSlot = -1;
        bool rebindArmed = false;

        HANDLE gameProcess = nullptr;
        DWORD gamePid = 0;
        bool stoppedByUser = false;
        bool crashPopupPending = false;
        DWORD lastCrashExitCode = 0;
        std::string lastCrashZipName;

        bool shaChecked = false;
        bool shaMatch = false;
        std::string elfSha256;
        std::string runtimeLogTail;

        fs::path activeMc0Dir, activeSaveDir;
        std::vector<SaveFileRow> saveFiles;
        uint64_t saveTotalBytes = 0;
        std::vector<ModEntryRow> modRows;

        std::string statusMsg;
        bool statusIsError = false;

        void SetStatus(const std::string &msg, bool isErr = false) { statusMsg = msg; statusIsError = isErr; }

        void DetectHardware()
        {
            SYSTEM_INFO si{};
            GetSystemInfo(&si);
            cpuCores = int(std::max<DWORD>(1, si.dwNumberOfProcessors));
            MEMORYSTATUSEX ms{};
            ms.dwLength = sizeof(ms);
            if (GlobalMemoryStatusEx(&ms))
                ramGb = double(ms.ullTotalPhys) / double(1024ull * 1024ull * 1024ull);

            // Detect best GPU adapter via DXGI so laptops with iGPU aren't auto-tuned to 3x+SSAO.
            IDXGIFactory *factory = nullptr;
            if (SUCCEEDED(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory))) && factory)
            {
                UINT idx = 0;
                IDXGIAdapter *adapter = nullptr;
                uint64_t bestVram = 0;
                std::string bestName;
                while (factory->EnumAdapters(idx++, &adapter) != DXGI_ERROR_NOT_FOUND)
                {
                    DXGI_ADAPTER_DESC desc{};
                    if (SUCCEEDED(adapter->GetDesc(&desc)))
                    {
                        const uint64_t vramMb = uint64_t(desc.DedicatedVideoMemory) / (1024ull * 1024ull);
                        char narrow[256]{};
                        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, narrow, sizeof(narrow) - 1, nullptr, nullptr);
                        const std::string nameStr(narrow);
                        if (nameStr.find("Microsoft Basic Render") == std::string::npos &&
                            (bestName.empty() || vramMb > bestVram))
                        {
                            bestVram = vramMb;
                            bestName = nameStr;
                        }
                    }
                    adapter->Release();
                }
                factory->Release();
                if (!bestName.empty())
                {
                    gpuName = bestName;
                    dedicatedVramMb = bestVram;
                    const bool looksDiscrete =
                        (bestName.find("RTX") != std::string::npos) ||
                        (bestName.find("GTX") != std::string::npos) ||
                        (bestName.find("RX ") != std::string::npos) ||
                        (bestName.find("Arc(TM) A") != std::string::npos) ||
                        (bestName.find("Arc(TM) B") != std::string::npos);
                    isIntegratedGpu = (!looksDiscrete && bestVram < 2600) ||
                        (bestName.find("UHD Graphics") != std::string::npos) ||
                        (bestName.find("Iris") != std::string::npos) ||
                        (bestName.find("Radeon(TM) Graphics") != std::string::npos && bestVram < 2600);
                }
            }
        }

        static std::string ExtractJsonString(const std::string &txt, const char *key)
        {
            const std::string needle = std::string("\"") + key + "\"";
            size_t pos = txt.find(needle);
            if (pos == std::string::npos) return {};
            pos = txt.find(':', pos + needle.size());
            if (pos == std::string::npos) return {};
            pos = txt.find('"', pos + 1);
            if (pos == std::string::npos) return {};
            std::string out;
            for (size_t i = pos + 1; i < txt.size(); ++i)
            {
                if (txt[i] == '\\' && i + 1 < txt.size()) { out.push_back(txt[++i]); continue; }
                if (txt[i] == '"') break;
                out.push_back(txt[i]);
            }
            return out;
        }

        static std::string EscapeJsonString(const std::string &s)
        {
            std::string out;
            out.reserve(s.size() + 8);
            for (char c : s)
            {
                if (c == '\\' || c == '"') out.push_back('\\');
                out.push_back(c);
            }
            return out;
        }

        void LoadPrefs()
        {
            const std::string txt = ReadTextFile(prefsPath);
            g_langId = !(txt.find("\"lang\": \"en\"") != std::string::npos || txt.find("\"lang\":\"en\"") != std::string::npos);
            showDebugConsole = (txt.find("\"debug_console\": true") != std::string::npos);
            const std::string rp = ExtractJsonString(txt, "runner_path");
            const std::string ep = ExtractJsonString(txt, "elf_path");
            if (!rp.empty()) customRunnerExe = Widen(rp);
            if (!ep.empty()) customElfPath = Widen(ep);
        }

        void SavePrefs() const
        {
            std::ostringstream ss;
            ss << "{\n  \"lang\": \"" << (g_langId ? "id" : "en") << "\",\n  \"debug_console\": "
               << (showDebugConsole ? "true" : "false");
            if (!customRunnerExe.empty())
                ss << ",\n  \"runner_path\": \"" << EscapeJsonString(PathUtf8(customRunnerExe)) << "\"";
            if (!customElfPath.empty())
                ss << ",\n  \"elf_path\": \"" << EscapeJsonString(PathUtf8(customElfPath)) << "\"";
            ss << "\n}\n";
            WriteTextAtomic(prefsPath, ss.str());
        }

        bool BrowseCustomFile(HWND ownerHwnd, const wchar_t *filter, fs::path &outSelected)
        {
            wchar_t fileBuf[MAX_PATH]{};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = ownerHwnd;
            ofn.lpstrFilter = filter;
            ofn.lpstrFile = fileBuf;
            ofn.nMaxFile = MAX_PATH;
            std::wstring initDir = root.wstring();
            ofn.lpstrInitialDir = initDir.c_str();
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW(&ofn)) return false;
            outSelected = fs::path(fileBuf);
            return true;
        }

        fs::path ResolveMc0Dir() const
        {
            std::error_code ec;
            if (!dataRoot.empty() && dataRoot != root)
                return dataRoot / "mc0";
            if (IsIsoFilePath(elfPath))
                return root / "mc0";
            const fs::path elfMc0 = elfPath.parent_path() / "mc0";
            const fs::path rootMc0 = root / "mc0";
            if (!elfPath.empty() && fs::exists(elfMc0, ec) && !fs::is_empty(elfMc0, ec)) return elfMc0;
            if (fs::exists(rootMc0, ec) && !fs::is_empty(rootMc0, ec)) return rootMc0;
            if (!elfPath.empty() && fs::exists(elfPath.parent_path(), ec)) return elfMc0;
            return rootMc0;
        }

        void RefreshSaves()
        {
            saveFiles.clear();
            saveTotalBytes = 0;
            activeMc0Dir = ResolveMc0Dir();
            std::error_code ec;
            activeSaveDir = activeMc0Dir / "BISLPM-66848XXX";
            if (!fs::exists(activeSaveDir, ec) && fs::exists(activeMc0Dir, ec))
            {
                for (const auto &ent : fs::directory_iterator(activeMc0Dir, ec))
                    if (ent.is_directory(ec) && ent.path().filename().string().rfind("BISLPM-66848", 0) == 0)
                    { activeSaveDir = ent.path(); break; }
            }
            if (!fs::exists(activeSaveDir, ec)) return;
            for (const auto &ent : fs::directory_iterator(activeSaveDir, ec))
            {
                if (!ent.is_regular_file(ec)) continue;
                SaveFileRow r{ent.path().filename().string(), ent.file_size(ec), ""};
                saveTotalBytes += r.sizeBytes;
                FILETIME ft{};
                HANDLE h = CreateFileW(ent.path().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h != INVALID_HANDLE_VALUE)
                {
                    if (GetFileTime(h, nullptr, nullptr, &ft))
                    {
                        FILETIME lft{};
                        SYSTEMTIME st{};
                        FileTimeToLocalFileTime(&ft, &lft);
                        FileTimeToSystemTime(&lft, &st);
                        char tbuf[32];
                        std::snprintf(tbuf, sizeof(tbuf), "%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
                        r.modified = tbuf;
                    }
                    CloseHandle(h);
                }
                saveFiles.push_back(std::move(r));
            }
            std::sort(saveFiles.begin(), saveFiles.end(), [](const SaveFileRow &a, const SaveFileRow &b) { return a.name < b.name; });
        }

        void RefreshElfSha()
        {
            shaChecked = true;
            if (elfPath.empty()) { shaMatch = false; elfSha256.clear(); return; }
            if (IsIsoFilePath(elfPath)) { shaMatch = true; elfSha256 = "ISO9660-STREAM"; return; }
            shaMatch = ComputeFileSha256(elfPath, elfSha256) && (elfSha256 == kExpectedElfSha256);
        }

        void RefreshRuntimeLog()
        {
            std::string full = ReadTextFile(logPath);
            if (full.size() > 16384u)
                full = "... (dipotong) ...\n" + full.substr(full.size() - 16384u);
            runtimeLogTail = std::move(full);
        }

        void PollGamepads(double nowSec)
        {
            if (nowSec - lastPadPollSec < 0.25) return;
            lastPadPollSec = nowSec;
            connectedPads = 0;
            for (DWORD i = 0; i < 4; ++i)
            {
                XINPUT_STATE st{};
                padConnected[i] = (XInputGetState(i, &st) == ERROR_SUCCESS);
                if (padConnected[i]) ++connectedPads;
            }
        }

        void RefreshMods()
        {
            modRows.clear();
            const fs::path modsDir = (dataRoot.empty() ? root : dataRoot) / "mods";
            std::error_code ec;
            if (!fs::exists(modsDir, ec)) return;

            std::map<std::string, bool> stateMap;
            {
                std::ifstream stIn(modsDir / "mods_state.ini");
                std::string ln;
                while (std::getline(stIn, ln))
                {
                    const size_t h = ln.find_first_of("#;");
                    if (h != std::string::npos) ln = ln.substr(0, h);
                    ln = Trim(ln);
                    const size_t eq = ln.find('=');
                    if (eq == std::string::npos) continue;
                    const std::string k = Trim(ln.substr(0, eq));
                    const std::string v = Lower(Trim(ln.substr(eq + 1)));
                    if (!k.empty()) stateMap[k] = (v == "1" || v == "true" || v == "on");
                }
            }

            for (const auto &ent : fs::directory_iterator(modsDir, ec))
            {
                if (!ent.is_directory(ec)) continue;
                const std::string folder = PathUtf8(ent.path().filename());
                if (folder.empty() || folder[0] == '.') continue;
                ModEntryRow r{folder, folder, "", true};
                std::ifstream tm(ent.path() / "mod.toml");
                std::string ln, author, ver;
                while (std::getline(tm, ln))
                {
                    const size_t h = ln.find('#');
                    if (h != std::string::npos) ln = ln.substr(0, h);
                    ln = Trim(ln);
                    const size_t eq = ln.find('=');
                    if (eq == std::string::npos) continue;
                    const std::string k = Lower(Trim(ln.substr(0, eq)));
                    std::string v = Trim(ln.substr(eq + 1));
                    if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'')) v = v.substr(1, v.size() - 2);
                    if (k == "name" && !v.empty()) r.name = v;
                    else if (k == "author") author = v;
                    else if (k == "version") ver = v;
                    else if (k == "enabled") r.enabled = (Lower(v) != "false" && v != "0");
                }
                auto sit = stateMap.find(folder);
                if (sit != stateMap.end()) r.enabled = sit->second;
                if (!ver.empty()) r.meta = "v" + ver;
                if (!author.empty()) r.meta += (r.meta.empty() ? "" : " · ") + author;
                modRows.push_back(std::move(r));
            }
            std::sort(modRows.begin(), modRows.end(), [](const ModEntryRow &a, const ModEntryRow &b) { return a.folder < b.folder; });
        }

        void SaveModsState() const
        {
            const fs::path modsDir = (dataRoot.empty() ? root : dataRoot) / "mods";
            std::error_code ec;
            fs::create_directories(modsDir, ec);
            std::ostringstream ss;
            ss << "[Mods]\n";
            for (const auto &m : modRows)
                ss << m.folder << "=" << (m.enabled ? 1 : 0) << "\n";
            WriteTextAtomic(modsDir / "mods_state.ini", ss.str());
        }

        std::string BundleCrashReport(DWORD exitCode)
        {
            const fs::path logsDir = (dataRoot.empty() ? root : dataRoot) / "04_LOGS";
            std::error_code ec;
            fs::create_directories(logsDir, ec);
            const std::string ts = TimestampNow();
            const fs::path stage = logsDir / ("_crash_stage_" + ts);
            fs::create_directories(stage, ec);

            std::ostringstream info;
            info << "Sengoku Basara 2: Heroes - Crash Diagnostic Bundle\n"
                 << "Timestamp : " << ts << "\n"
                 << "ExitCode  : 0x" << std::hex << std::uppercase << exitCode << std::dec << " (" << exitCode << ")\n"
                 << "CPU Cores : " << cpuCores << "\n"
                 << "RAM (GB)  : " << std::fixed << std::setprecision(1) << ramGb << "\n"
                 << "Runner    : " << PathUtf8(runnerExe) << "\n"
                 << "ELF SHA256: " << elfSha256 << " (match=" << (shaMatch ? 1 : 0) << ")\n";
            WriteTextAtomic(stage / "crash_info.txt", info.str());
            if (fs::is_regular_file(logPath, ec)) fs::copy_file(logPath, stage / "last_run.log", fs::copy_options::overwrite_existing, ec);
            if (fs::is_regular_file(iniPath, ec)) fs::copy_file(iniPath, stage / "basara2.ini", fs::copy_options::overwrite_existing, ec);
            if (fs::is_regular_file(controlsPath, ec)) fs::copy_file(controlsPath, stage / "controls.ini", fs::copy_options::overwrite_existing, ec);

            const std::string zipName = "crash_report_" + ts + ".zip";
            const fs::path destZip = logsDir / zipName;
            std::wstring psCmd = L"-NoProfile -ExecutionPolicy Bypass -Command \"Compress-Archive -LiteralPath '" +
                                 PsEscapeSingleW(stage.wstring()) + L"\\*' -DestinationPath '" + PsEscapeSingleW(destZip.wstring()) + L"' -Force\"";
            SHELLEXECUTEINFOW sei{sizeof(SHELLEXECUTEINFOW), SEE_MASK_NOCLOSEPROCESS, nullptr, L"open", L"powershell.exe",
                                  psCmd.c_str(), nullptr, SW_HIDE};
            if (ShellExecuteExW(&sei) && sei.hProcess)
            {
                WaitForSingleObject(sei.hProcess, 10000);
                CloseHandle(sei.hProcess);
            }
            fs::remove_all(stage, ec);
            return fs::is_regular_file(destZip, ec) ? zipName : std::string();
        }

        bool ExtractPs2Iso(HWND ownerHwnd)
        {
            fs::path isoFile;
            if (!BrowseCustomFile(ownerHwnd, L"PS2 ISO Image (*.iso)\0*.iso\0All Files (*.*)\0*.*\0", isoFile))
                return false;

            const fs::path destDir = (dataRoot.empty() ? root : dataRoot) / "00_GAME_DUMP" / "extracted";
            std::error_code ec;
            fs::create_directories(destDir, ec);
            const fs::path scriptPath = (dataRoot.empty() ? root : dataRoot) / "04_LOGS" / "_extract_iso_tmp.ps1";
            fs::create_directories(scriptPath.parent_path(), ec);

            std::ostringstream ps;
            ps << "$ErrorActionPreference = 'Stop'\n"
               << "$iso = '" << PsEscapeSingle(PathUtf8(isoFile)) << "'\n"
               << "$dst = '" << PsEscapeSingle(PathUtf8(destDir)) << "'\n"
               << "$mounted = $null\n"
               << "try {\n"
               << "  $mounted = Mount-DiskImage -ImagePath $iso -PassThru\n"
               << "  $vol = $mounted | Get-Volume\n"
               << "  $drv = $vol.DriveLetter + ':\\'\n"
               << "  if (Test-Path (Join-Path $drv 'SLPM_668.48')) { Copy-Item (Join-Path $drv 'SLPM_668.48') -Destination $dst -Force }\n"
               << "  if (Test-Path (Join-Path $drv 'LINKDATA')) { Copy-Item (Join-Path $drv 'LINKDATA') -Destination $dst -Recurse -Force }\n"
               << "} finally {\n"
               << "  if ($mounted) { Dismount-DiskImage -ImagePath $iso -ErrorAction SilentlyContinue | Out-Null }\n"
               << "}\n";
            WriteTextAtomic(scriptPath, ps.str());

            std::wstring psArgs = L"-NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath.wstring() + L"\"";
            SHELLEXECUTEINFOW sei{sizeof(SHELLEXECUTEINFOW), SEE_MASK_NOCLOSEPROCESS, nullptr, L"open", L"powershell.exe",
                                  psArgs.c_str(), nullptr, SW_SHOWNORMAL};
            if (!ShellExecuteExW(&sei) || !sei.hProcess)
            {
                fs::remove(scriptPath, ec);
                return false;
            }
            WaitForSingleObject(sei.hProcess, 300000);
            DWORD rc = 1;
            GetExitCodeProcess(sei.hProcess, &rc);
            CloseHandle(sei.hProcess);
            fs::remove(scriptPath, ec);

            elfPath = FindElfPath(root, customElfPath);
            RefreshElfSha();
            RefreshSaves();
            if (rc == 0 && !elfPath.empty())
            {
                SetStatus(T("ISO selesai diekstrak ke 00_GAME_DUMP/extracted.", "ISO extracted to 00_GAME_DUMP/extracted."));
                return true;
            }
            SetStatus(T("Gagal mengekstrak SLPM_668.48 dari ISO.", "Failed to extract SLPM_668.48 from ISO."), true);
            return false;
        }

        bool IsGameRunning()
        {
            if (!gameProcess) return false;
            if (WaitForSingleObject(gameProcess, 0) == WAIT_TIMEOUT) return true;
            DWORD exitCode = 0;
            GetExitCodeProcess(gameProcess, &exitCode);
            CloseHandle(gameProcess);
            gameProcess = nullptr;
            gamePid = 0;
            RefreshRuntimeLog();
            if (!stoppedByUser && exitCode != 0 && exitCode != 0x40010004u && exitCode != 0xC000013Au)
            {
                lastCrashExitCode = exitCode;
                lastCrashZipName = BundleCrashReport(exitCode);
                crashPopupPending = true;
                SetStatus(T("Game berhenti tidak wajar. Log disimpan di 04_LOGS.", "Game exited unexpectedly. Crash log saved to 04_LOGS."), true);
            }
            else
            {
                SetStatus(T("Game ditutup.", "Game closed."));
            }
            stoppedByUser = false;
            return false;
        }

        void StopGame()
        {
            if (!gameProcess) return;
            stoppedByUser = true;
            TerminateProcess(gameProcess, 0);
            WaitForSingleObject(gameProcess, 3000);
            CloseHandle(gameProcess);
            gameProcess = nullptr;
            gamePid = 0;
            RefreshRuntimeLog();
            SetStatus(T("Game dihentikan.", "Game stopped."));
        }

        void LaunchGame()
        {
            if (IsGameRunning()) return;
            stoppedByUser = false;
            if (runnerExe.empty() || elfPath.empty())
            {
                SetStatus(T("Runner atau ELF SLPM_668.48 tidak ditemukan.", "Runner or SLPM_668.48 ELF missing."), true);
                return;
            }
            ini.Save(iniPath);
            controls.Save(controlsPath);

            SetEnvironmentVariableW(L"BASARA_HOST_GS", L"1");
            SetEnvironmentVariableW(L"BASARA_INI_PATH", iniPath.c_str());
            SetEnvironmentVariableW(L"BASARA_CONTROLS_PATH", controlsPath.c_str());
            SetEnvironmentVariableW(L"BASARA_HIDE_CONSOLE", showDebugConsole ? L"0" : L"1");

            const char *safeVars[] = {"BASARA_ASPECT", "BASARA_GS_UPSCALE", "BASARA_PCSX2_GS", "BASARA_FULLSCREEN",
                                      "BASARA_ANISO", "BASARA_FXAA", "BASARA_SHADE_BOOST", "BASARA_CAS_SHARPEN",
                                      "BASARA_PRESENT_FILTER", "BASARA_SPRITE_UPSCALE", "BASARA_MIPMAPS_3D", "BASARA_SSAO",
                                      "BASARA_HDR_BLOOM", "BASARA_TONEMAP", "BASARA_DRAW_DISTANCE", "BASARA_DISABLE_MOTION_BLUR",
                                      "BASARA_TEXT_LANG", "BASARA_CAMERA_FOV", "BASARA_FMV_BLUR_SIDEBARS",
                                      "BASARA_FAST_FORWARD", "BASARA_FAST_FORWARD_SPEED", "BASARA_RUMBLE_STRENGTH",
                                      "BASARA_DEPTH_FOG", "BASARA_RIM_LIGHT", "BASARA_WATER_CONTACT_FX",
                                      "BASARA_VFX_BLOOM_BOOST", "BASARA_FIX_Z_FIGHTING", "BASARA_FRAME_PACING"};
            if (safeMode)
            {
                SetEnvironmentVariableW(L"BASARA_ASPECT", L"4:3");
                SetEnvironmentVariableW(L"BASARA_GS_UPSCALE", L"1");
                SetEnvironmentVariableW(L"BASARA_PCSX2_GS", L"0");
                SetEnvironmentVariableW(L"BASARA_FULLSCREEN", L"0");
                SetEnvironmentVariableW(L"BASARA_ANISO", L"0");
                SetEnvironmentVariableW(L"BASARA_FXAA", L"0");
                SetEnvironmentVariableW(L"BASARA_SHADE_BOOST", L"0");
                SetEnvironmentVariableW(L"BASARA_CAS_SHARPEN", L"0");
                SetEnvironmentVariableW(L"BASARA_PRESENT_FILTER", L"0");
                SetEnvironmentVariableW(L"BASARA_SPRITE_UPSCALE", L"0");
                SetEnvironmentVariableW(L"BASARA_MIPMAPS_3D", L"0");
                SetEnvironmentVariableW(L"BASARA_SSAO", L"0");
                SetEnvironmentVariableW(L"BASARA_HDR_BLOOM", L"0");
                SetEnvironmentVariableW(L"BASARA_TONEMAP", L"0");
                SetEnvironmentVariableW(L"BASARA_DRAW_DISTANCE", L"0");
                SetEnvironmentVariableW(L"BASARA_DISABLE_MOTION_BLUR", L"0");
                SetEnvironmentVariableW(L"BASARA_TEXT_LANG", L"jp");
            }
            else
            {
                for (const char *v : safeVars) SetEnvironmentVariableW(Widen(v).c_str(), nullptr);
            }

            std::error_code ec;
            fs::create_directories(logPath.parent_path(), ec);

            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            DWORD creationFlags = showDebugConsole ? CREATE_NEW_CONSOLE : CREATE_NO_WINDOW;
            HANDLE hLog = INVALID_HANDLE_VALUE;
            if (!showDebugConsole)
            {
                SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
                hLog = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (hLog != INVALID_HANDLE_VALUE)
                {
                    si.dwFlags |= STARTF_USESTDHANDLES;
                    si.hStdOutput = hLog;
                    si.hStdError = hLog;
                    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
                }
            }

            std::wstring cmd = IsIsoFilePath(elfPath)
                ? (L"\"" + runnerExe.wstring() + L"\" --game \"" + elfPath.wstring() + L"\"")
                : (L"\"" + runnerExe.wstring() + L"\" \"" + elfPath.wstring() + L"\"");
            std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
            cmdBuf.push_back(L'\0');

            const BOOL ok = CreateProcessW(runnerExe.c_str(), cmdBuf.data(), nullptr, nullptr,
                                           !showDebugConsole && hLog != INVALID_HANDLE_VALUE,
                                           creationFlags, nullptr, root.c_str(), &si, &pi);
            if (hLog != INVALID_HANDLE_VALUE) CloseHandle(hLog);
            if (!ok) { SetStatus(T("Gagal menjalankan game.", "Failed to start game."), true); return; }

            CloseHandle(pi.hThread);
            gameProcess = pi.hProcess;
            gamePid = pi.dwProcessId;
            SetStatus(T("Game sedang berjalan...", "Game running..."));
        }

        int CurrentPresetIdx() const
        {
            if (ini.Int("pcsx2_gs", 0) != 0) return -1;
            const float up = ini.Float("upscale", 2.0f);
            if (std::abs(up - 1.0f) < 0.2f) return 0;
            if (std::abs(up - 2.0f) < 0.2f) return 1;
            if (std::abs(up - 3.0f) < 0.2f) return 2;
            if (std::abs(up - 4.0f) < 0.2f) return 3;
            return -1;
        }

        const char *CurrentPresetLabel() const
        {
            switch (CurrentPresetIdx())
            {
            case 0: return T("Ringan (iGPU / 1x)", "Light (iGPU / 1x)");
            case 1: return T("Seimbang (2x)", "Balanced (2x)");
            case 2: return T("HD Remaster (3x)", "HD Remaster (3x)");
            case 3: return T("Ultra (4x)", "Ultra (4x)");
            default: return T("Kustom", "Custom");
            }
        }

        void ApplyQualityPreset(int level)
        {
            ini.Set("pcsx2_gs", "0");
            ini.SetBool("vsync", true);
            ini.SetBool("half_pixel_bloom", true);
            ini.SetBool("true_widescreen_3d", true);
            ini.SetBool("keep_hud_43", true);
            if (level == 0)
            {
                ini.Set("upscale", "1"); ini.Set("anisotropy", "2"); ini.Set("cas_sharpen", "0"); ini.SetBool("fxaa", false);
                ini.SetInt("present_filter", 0); ini.SetInt("sprite_upscale", 0); ini.SetBool("mipmaps_3d", true);
                ini.SetInt("ssao", 0); ini.SetBool("hdr_bloom", false); ini.SetInt("tonemap", 0);
                ini.SetInt("draw_distance", 0); ini.SetBool("disable_motion_blur", false);
                ini.SetInt("depth_fog", 0); ini.SetInt("rim_light", 0); ini.SetBool("water_contact_fx", false);
                ini.SetBool("vfx_bloom_boost", false); ini.SetBool("fix_z_fighting", false); ini.SetBool("frame_pacing", true);
            }
            else if (level == 1)
            {
                ini.Set("upscale", "2"); ini.Set("anisotropy", "4"); ini.Set("cas_sharpen", "0.2"); ini.SetBool("fxaa", true);
                ini.SetInt("present_filter", 1); ini.SetInt("sprite_upscale", 0); ini.SetBool("mipmaps_3d", true);
                ini.SetInt("ssao", 0); ini.SetBool("hdr_bloom", false); ini.SetInt("tonemap", 0);
                ini.SetInt("draw_distance", 1); ini.SetBool("disable_motion_blur", false);
                ini.SetInt("depth_fog", 1); ini.SetInt("rim_light", 1); ini.SetBool("water_contact_fx", false);
                ini.SetBool("vfx_bloom_boost", false); ini.SetBool("fix_z_fighting", true); ini.SetBool("frame_pacing", true);
            }
            else if (level == 2)
            {
                ini.Set("upscale", "3"); ini.Set("anisotropy", "8"); ini.Set("cas_sharpen", "0.35"); ini.SetBool("fxaa", true);
                ini.SetInt("present_filter", 2); ini.SetInt("sprite_upscale", 1); ini.SetBool("mipmaps_3d", true);
                ini.SetInt("ssao", 1); ini.SetBool("hdr_bloom", true); ini.SetInt("tonemap", 1);
                ini.SetInt("draw_distance", 1); ini.SetBool("disable_motion_blur", false);
                ini.SetInt("depth_fog", 1); ini.SetInt("rim_light", 1); ini.SetBool("water_contact_fx", true);
                ini.SetBool("vfx_bloom_boost", true); ini.SetBool("fix_z_fighting", true); ini.SetBool("frame_pacing", true);
            }
            else
            {
                ini.Set("upscale", "4"); ini.Set("anisotropy", "16"); ini.Set("cas_sharpen", "0.4"); ini.SetBool("fxaa", false);
                ini.SetInt("present_filter", 2); ini.SetInt("sprite_upscale", 1); ini.SetBool("mipmaps_3d", true);
                ini.SetInt("ssao", 2); ini.SetBool("hdr_bloom", true); ini.SetInt("tonemap", 1);
                ini.SetInt("draw_distance", 2); ini.SetBool("disable_motion_blur", true);
                ini.SetInt("depth_fog", 2); ini.SetInt("rim_light", 2); ini.SetBool("water_contact_fx", true);
                ini.SetBool("vfx_bloom_boost", true); ini.SetBool("fix_z_fighting", true); ini.SetBool("frame_pacing", true);
            }
            ini.Save(iniPath);
            SetStatus(T("Preset grafis disimpan.", "Graphics preset saved."));
        }

        void AutoTuneForPc()
        {
            if (isIntegratedGpu)
                ApplyQualityPreset(0);
            else if (dedicatedVramMb >= 6000 && ramGb >= 12.0)
                ApplyQualityPreset(3);
            else if (dedicatedVramMb >= 3000 && ramGb >= 7.5)
                ApplyQualityPreset(2);
            else if (cpuCores >= 4 && ramGb >= 7.5)
                ApplyQualityPreset(1);
            else
                ApplyQualityPreset(0);
        }

        bool BackupSavesZip(std::string &outZipName)
        {
            RefreshSaves();
            std::error_code ec;
            if (!fs::exists(activeMc0Dir, ec)) return false;
            const fs::path bakDir = (dataRoot.empty() ? root : dataRoot) / "backups";
            fs::create_directories(bakDir, ec);
            outZipName = "mc0_backup_" + TimestampNow() + ".zip";
            const fs::path destZip = bakDir / outZipName;
            std::wstring psCmd = L"-NoProfile -ExecutionPolicy Bypass -Command \"Compress-Archive -Path '" +
                                 PsEscapeSingleW(activeMc0Dir.wstring()) + L"\\*' -DestinationPath '" + PsEscapeSingleW(destZip.wstring()) + L"' -Force\"";
            SHELLEXECUTEINFOW sei{sizeof(SHELLEXECUTEINFOW), SEE_MASK_NOCLOSEPROCESS, nullptr, L"open", L"powershell.exe",
                                  psCmd.c_str(), nullptr, SW_HIDE};
            if (!ShellExecuteExW(&sei) || !sei.hProcess) return false;
            WaitForSingleObject(sei.hProcess, 15000);
            DWORD code = 1;
            GetExitCodeProcess(sei.hProcess, &code);
            CloseHandle(sei.hProcess);
            return code == 0 && fs::is_regular_file(destZip, ec);
        }

        bool RestoreSavesZip(HWND ownerHwnd)
        {
            wchar_t fileBuf[MAX_PATH]{};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = ownerHwnd;
            ofn.lpstrFilter = L"ZIP Archives (*.zip)\0*.zip\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = fileBuf;
            ofn.nMaxFile = MAX_PATH;
            const fs::path initDir = (dataRoot.empty() ? root : dataRoot) / "backups";
            std::wstring initStr = initDir.wstring();
            ofn.lpstrInitialDir = fs::exists(initDir) ? initStr.c_str() : nullptr;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW(&ofn)) return false;

            const fs::path mc0 = ResolveMc0Dir();
            std::error_code ec;
            if (fs::exists(mc0, ec) && !fs::is_empty(mc0, ec))
                fs::copy(mc0, mc0.parent_path() / ("mc0.bak_" + TimestampNow()), fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            fs::create_directories(mc0, ec);

            std::wstring psCmd = L"-NoProfile -ExecutionPolicy Bypass -Command \"Expand-Archive -LiteralPath '" +
                                 PsEscapeSingleW(std::wstring(fileBuf)) + L"' -DestinationPath '" + PsEscapeSingleW(mc0.wstring()) + L"' -Force\"";
            SHELLEXECUTEINFOW sei{sizeof(SHELLEXECUTEINFOW), SEE_MASK_NOCLOSEPROCESS, nullptr, L"open", L"powershell.exe",
                                  psCmd.c_str(), nullptr, SW_HIDE};
            if (!ShellExecuteExW(&sei) || !sei.hProcess) return false;
            WaitForSingleObject(sei.hProcess, 15000);
            DWORD code = 1;
            GetExitCodeProcess(sei.hProcess, &code);
            CloseHandle(sei.hProcess);
            RefreshSaves();
            return code == 0;
        }

        bool ImportPcsx2Card(HWND ownerHwnd)
        {
            wchar_t fileBuf[MAX_PATH]{};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = ownerHwnd;
            ofn.lpstrFilter = L"PS2 Memory Card (*.ps2)\0*.ps2\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = fileBuf;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW(&ofn)) return false;

            std::string summary;
            const bool ok = Ps2McImporter::ExtractSaveDir(fs::path(fileBuf), ResolveMc0Dir(), "BISLPM-66848XXX", summary);
            RefreshSaves();
            SetStatus(summary, !ok);
            return ok;
        }

        void Init()
        {
            root = DetectRootDir();
            if (const wchar_t *rlData = _wgetenv(L"RECOMPLAUNCHER_DATA"); rlData && *rlData)
                dataRoot = fs::path(rlData).lexically_normal();
            else
                dataRoot = root;
            iniPath = dataRoot / "basara2.ini";
            controlsPath = dataRoot / "controls.ini";
            prefsPath = dataRoot / "launcher_prefs.json";
            logPath = dataRoot / "04_LOGS" / "last_run.log";
            runnerExe = FindRunnerExe(root);
            elfPath = FindElfPath(root);
            if (elfPath.empty() && dataRoot != root)
                elfPath = FindElfPath(dataRoot);

            DetectHardware();
            LoadPrefs();
            runnerExe = FindRunnerExe(root, customRunnerExe);
            elfPath = FindElfPath(root, customElfPath);
            ini.Load(iniPath);
            {
                std::error_code ec;
                const bool hasIni = fs::is_regular_file(iniPath, ec);
                const bool hasPrefs = fs::is_regular_file(prefsPath, ec);
                if (hasIni && (!hasPrefs || fs::last_write_time(iniPath, ec) > fs::last_write_time(prefsPath, ec)))
                {
                    const std::string ul = Lower(ini.Get("ui_language", "id"));
                    g_langId = !(ul == "en" || ul == "english" || ul == "2");
                }
                else
                {
                    ini.Set("ui_language", g_langId ? "id" : "en");
                }
            }
            controls.Load(controlsPath);
            RefreshSaves();
            RefreshMods();
            RefreshElfSha();
            RefreshRuntimeLog();
            SetStatus(T("Siap", "Ready"));
        }
    };

    LauncherApp g_app;

    // =========================================================================
    // Bespoke AAA Owner-Drawn Vector Controls (No Stock ImGui Boxes!)
    // =========================================================================

    void DrawSectionEyebrow(const char *txt, float width)
    {
        if (g_fontEyebrow) ImGui::PushFont(g_fontEyebrow);
        ImGui::TextColored(Pal::Gold, "%s", txt);
        if (g_fontEyebrow) ImGui::PopFont();
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        dl->AddLine(p0, ImVec2(p0.x + width, p0.y), V4ToU32(Pal::Hairline), 1.0f);
        ImGui::Dummy(ImVec2(0, 8.0f * g_dpiScale));
    }

    bool AaaToggleRow(const char *id, const char *label, const char *subLabel, bool *v, float rowW)
    {
        ImGui::PushID(id);
        const float h = (subLabel && *subLabel) ? 46.0f * g_dpiScale : 34.0f * g_dpiScale;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + rowW, p0.y + h);

        ImGui::InvisibleButton("##tog", ImVec2(rowW, h));
        const bool hovered = ImGui::IsItemHovered();
        const bool clicked = ImGui::IsItemClicked();
        if (clicked) *v = !*v;

        ImDrawList *dl = ImGui::GetWindowDrawList();
        if (hovered)
            dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 10), 4.0f * g_dpiScale);

        if (g_fontSemi) ImGui::PushFont(g_fontSemi);
        const float titleY = (subLabel && *subLabel) ? (p0.y + 4.0f * g_dpiScale) : (p0.y + (h - ImGui::GetFontSize()) * 0.5f);
        dl->AddText(ImVec2(p0.x + 4.0f * g_dpiScale, titleY), V4ToU32(Pal::Ivory), label);
        if (g_fontSemi) ImGui::PopFont();

        if (subLabel && *subLabel)
        {
            if (g_fontSmall) ImGui::PushFont(g_fontSmall);
            dl->AddText(ImVec2(p0.x + 4.0f * g_dpiScale, p0.y + 23.0f * g_dpiScale), V4ToU32(Pal::Muted), subLabel);
            if (g_fontSmall) ImGui::PopFont();
        }

        // Sleek AAA pill switch on right
        const float swW = 42.0f * g_dpiScale;
        const float swH = 20.0f * g_dpiScale;
        const ImVec2 sp0(p1.x - swW - 6.0f * g_dpiScale, p0.y + (h - swH) * 0.5f);
        const ImVec2 sp1(sp0.x + swW, sp0.y + swH);
        const ImU32 trackCol = *v ? IM_COL32(217, 174, 87, hovered ? 235 : 205) : IM_COL32(40, 44, 54, hovered ? 255 : 220);
        dl->AddRectFilled(sp0, sp1, trackCol, swH * 0.5f);
        dl->AddRect(sp0, sp1, *v ? IM_COL32(238, 198, 111, 200) : IM_COL32(255, 255, 255, 28), swH * 0.5f);

        const float knobR = (swH - 6.0f * g_dpiScale) * 0.5f;
        const float knobX = *v ? (sp1.x - knobR - 3.5f * g_dpiScale) : (sp0.x + knobR + 3.5f * g_dpiScale);
        dl->AddCircleFilled(ImVec2(knobX, (sp0.y + sp1.y) * 0.5f), knobR,
                            *v ? IM_COL32(14, 15, 19, 255) : IM_COL32(210, 208, 200, 240), 20);

        dl->AddLine(ImVec2(p0.x, p1.y), ImVec2(p1.x, p1.y), V4ToU32(Pal::Hairline), 1.0f);
        ImGui::PopID();
        return clicked;
    }

    bool AaaSegmentedRow(const char *id, const char *label, int *idx, const char *const *items, int count, float rowW)
    {
        ImGui::PushID(id);
        bool changed = false;
        const float h = 42.0f * g_dpiScale;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + rowW, p0.y + h);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        if (g_fontSemi) ImGui::PushFont(g_fontSemi);
        dl->AddText(ImVec2(p0.x + 4.0f * g_dpiScale, p0.y + (h - ImGui::GetFontSize()) * 0.5f),
                    V4ToU32(Pal::Ivory), label);
        if (g_fontSemi) ImGui::PopFont();

        const float segTotalW = std::min(rowW * 0.58f, 480.0f * g_dpiScale);
        const float segH = 30.0f * g_dpiScale;
        const ImVec2 seg0(p1.x - segTotalW - 4.0f * g_dpiScale, p0.y + (h - segH) * 0.5f);
        const ImVec2 seg1(seg0.x + segTotalW, seg0.y + segH);
        dl->AddRectFilled(seg0, seg1, IM_COL32(14, 16, 22, 230), 4.0f * g_dpiScale);
        dl->AddRect(seg0, seg1, IM_COL32(255, 255, 255, 26), 4.0f * g_dpiScale);

        const float cellW = segTotalW / float(count);
        if (g_fontSmall) ImGui::PushFont(g_fontSmall);
        for (int i = 0; i < count; ++i)
        {
            const ImVec2 c0(seg0.x + i * cellW, seg0.y);
            const ImVec2 c1(c0.x + cellW, seg1.y);
            ImGui::SetCursorScreenPos(c0);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##seg", ImVec2(cellW, segH));
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked() && *idx != i)
            {
                *idx = i;
                changed = true;
            }
            const bool active = (*idx == i);
            if (active)
            {
                dl->AddRectFilled(ImVec2(c0.x + 2.0f, c0.y + 2.0f), ImVec2(c1.x - 2.0f, c1.y - 2.0f),
                                  V4Alpha(Pal::Gold, 0.20f), 3.0f * g_dpiScale);
                dl->AddRect(ImVec2(c0.x + 2.0f, c0.y + 2.0f), ImVec2(c1.x - 2.0f, c1.y - 2.0f),
                            V4Alpha(Pal::Gold, 0.65f), 3.0f * g_dpiScale);
            }
            else if (hov)
            {
                dl->AddRectFilled(ImVec2(c0.x + 2.0f, c0.y + 2.0f), ImVec2(c1.x - 2.0f, c1.y - 2.0f),
                                  IM_COL32(255, 255, 255, 14), 3.0f * g_dpiScale);
            }
            const ImVec2 tsz = ImGui::CalcTextSize(items[i]);
            dl->AddText(ImVec2(c0.x + (cellW - tsz.x) * 0.5f, c0.y + (segH - tsz.y) * 0.5f),
                        active ? V4ToU32(Pal::GoldBright) : V4ToU32(hov ? Pal::Ivory : Pal::Muted),
                        items[i]);
            ImGui::PopID();
        }
        if (g_fontSmall) ImGui::PopFont();

        dl->AddLine(ImVec2(p0.x, p1.y), ImVec2(p1.x, p1.y), V4ToU32(Pal::Hairline), 1.0f);
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
        ImGui::Dummy(ImVec2(rowW, 2.0f * g_dpiScale));
        ImGui::PopID();
        return changed;
    }

    bool AaaSliderFloatRow(const char *id, const char *label, float *val, float vmin, float vmax, const char *fmt, float rowW)
    {
        ImGui::PushID(id);
        bool changed = false;
        const float h = 40.0f * g_dpiScale;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + rowW, p0.y + h);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        if (g_fontSemi) ImGui::PushFont(g_fontSemi);
        dl->AddText(ImVec2(p0.x + 4.0f * g_dpiScale, p0.y + (h - ImGui::GetFontSize()) * 0.5f),
                    V4ToU32(Pal::Ivory), label);
        if (g_fontSemi) ImGui::PopFont();

        const float valW = 58.0f * g_dpiScale;
        const float trackW = std::min(rowW * 0.44f, 340.0f * g_dpiScale);
        const float hitH = 26.0f * g_dpiScale;
        const ImVec2 tr0(p1.x - valW - trackW - 12.0f * g_dpiScale, p0.y + (h - hitH) * 0.5f);

        ImGui::SetCursorScreenPos(tr0);
        ImGui::InvisibleButton("##sl", ImVec2(trackW, hitH));
        const bool hov = ImGui::IsItemHovered();
        const bool act = ImGui::IsItemActive();
        if (act && ImGui::IsMouseDown(0))
        {
            const float mx = ImGui::GetIO().MousePos.x;
            const float t = std::clamp((mx - tr0.x) / trackW, 0.0f, 1.0f);
            const float nv = vmin + t * (vmax - vmin);
            if (std::abs(nv - *val) > 1e-4f) { *val = nv; changed = true; }
        }

        const float norm = std::clamp((*val - vmin) / std::max(1e-5f, vmax - vmin), 0.0f, 1.0f);
        const float midY = tr0.y + hitH * 0.5f;
        const float th = 3.5f * g_dpiScale;
        dl->AddRectFilled(ImVec2(tr0.x, midY - th * 0.5f), ImVec2(tr0.x + trackW, midY + th * 0.5f),
                          IM_COL32(42, 46, 56, 255), th * 0.5f);
        if (norm > 0.0f)
        {
            dl->AddRectFilled(ImVec2(tr0.x, midY - th * 0.5f), ImVec2(tr0.x + trackW * norm, midY + th * 0.5f),
                              V4ToU32(Pal::Gold), th * 0.5f);
        }
        const float knobR = (act || hov) ? 7.5f * g_dpiScale : 6.0f * g_dpiScale;
        dl->AddCircleFilled(ImVec2(tr0.x + trackW * norm, midY), knobR, V4ToU32(Pal::Ivory), 20);
        dl->AddCircle(ImVec2(tr0.x + trackW * norm, midY), knobR, V4Alpha(Pal::Gold, 0.9f), 20, 1.5f);

        char vbuf[32];
        std::snprintf(vbuf, sizeof(vbuf), fmt, *val);
        if (g_fontMono) ImGui::PushFont(g_fontMono);
        const ImVec2 vsz = ImGui::CalcTextSize(vbuf);
        dl->AddText(ImVec2(p1.x - vsz.x - 6.0f * g_dpiScale, p0.y + (h - vsz.y) * 0.5f),
                    V4ToU32(Pal::GoldBright), vbuf);
        if (g_fontMono) ImGui::PopFont();

        dl->AddLine(ImVec2(p0.x, p1.y), ImVec2(p1.x, p1.y), V4ToU32(Pal::Hairline), 1.0f);
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
        ImGui::Dummy(ImVec2(rowW, 2.0f * g_dpiScale));
        ImGui::PopID();
        return changed;
    }

    bool AaaSliderIntRow(const char *id, const char *label, int *val, int vmin, int vmax, const char *suffix, float rowW)
    {
        float fval = static_cast<float>(*val);
        char fmt[16];
        std::snprintf(fmt, sizeof(fmt), "%%.0f%s", suffix);
        if (AaaSliderFloatRow(id, label, &fval, static_cast<float>(vmin), static_cast<float>(vmax), fmt, rowW))
        {
            const int nv = std::clamp(static_cast<int>(std::round(fval)), vmin, vmax);
            if (nv != *val) { *val = nv; return true; }
        }
        return false;
    }

    bool AaaActionBtn(const char *id, const char *label, float w, float h, bool accent = false)
    {
        ImGui::PushID(id);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + w, p0.y + h);
        ImGui::InvisibleButton("##abtn", ImVec2(w, h));
        const bool hov = ImGui::IsItemHovered();
        const bool down = ImGui::IsItemActive();
        const bool clk = ImGui::IsItemClicked();

        ImDrawList *dl = ImGui::GetWindowDrawList();
        ImU32 bg = accent
                       ? V4ToU32(down ? Pal::CrimsonDown : (hov ? Pal::CrimsonHover : Pal::Crimson))
                       : (down ? IM_COL32(42, 47, 58, 240) : (hov ? IM_COL32(34, 38, 48, 230) : IM_COL32(22, 25, 33, 220)));
        dl->AddRectFilled(p0, p1, bg, 4.0f * g_dpiScale);
        dl->AddRect(p0, p1, accent ? IM_COL32(255, 195, 165, 80) : IM_COL32(255, 255, 255, hov ? 65 : 28),
                    4.0f * g_dpiScale);
        if (g_fontSemi) ImGui::PushFont(g_fontSemi);
        const ImVec2 tsz = ImGui::CalcTextSize(label);
        dl->AddText(ImVec2(p0.x + (w - tsz.x) * 0.5f, p0.y + (h - tsz.y) * 0.5f),
                    V4ToU32(Pal::Ivory), label);
        if (g_fontSemi) ImGui::PopFont();
        ImGui::PopID();
        return clk;
    }

    // =========================================================================
    // Background, Embers, Frameless Chrome & Tabs
    // =========================================================================

    void RenderBackdrop(float scale, bool dimmedForOverlay, float dt)
    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();

        if (g_texHero.srv && g_texHero.width > 0 && g_texHero.height > 0)
        {
            // Cover-fit maintaining exact aspect without squishing characters
            const float winAsp = ws.x / std::max(1.0f, ws.y);
            const float texAsp = float(g_texHero.width) / float(g_texHero.height);
            ImVec2 uv0(0, 0), uv1(1, 1);
            if (winAsp > texAsp)
            {
                const float trimY = (1.0f - texAsp / winAsp) * 0.5f;
                uv0.y = trimY;
                uv1.y = 1.0f - trimY;
            }
            else
            {
                const float trimX = (1.0f - winAsp / texAsp) * 0.5f;
                uv0.x = trimX;
                uv1.x = 1.0f - trimX;
            }
            dl->AddImage(reinterpret_cast<ImTextureID>(g_texHero.srv), wp, ImVec2(wp.x + ws.x, wp.y + ws.y), uv0, uv1);
        }
        else
        {
            dl->AddRectFilled(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), V4ToU32(Pal::Obsidian));
        }

        if (dimmedForOverlay)
        {
            dl->AddRectFilled(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), IM_COL32(8, 10, 14, 228));
        }
        else
        {
            // Ambient slowly rising ember motes across dark ink stage
            const float tNow = float(ImGui::GetTime());
            for (auto &e : g_embers)
            {
                e.x += e.vx * dt;
                e.y += e.vy * dt;
                if (e.y < -0.02f) { e.y = 1.02f; e.x = std::fmod(e.x + 0.37f, 0.85f); }
                if (e.x > 1.02f) e.x -= 0.90f;
                const float flicker = 0.65f + 0.35f * std::sin(tNow * 2.2f + e.phase);
                const float a = e.alpha * flicker * std::clamp((0.88f - e.x) * 2.0f, 0.1f, 1.0f);
                const ImVec2 pos(wp.x + e.x * ws.x, wp.y + e.y * ws.y);
                dl->AddCircleFilled(pos, e.radius * scale * 2.2f, IM_COL32(226, 152, 65, int(a * 55)), 12);
                dl->AddCircleFilled(pos, e.radius * scale, IM_COL32(246, 206, 118, int(a * 255)), 10);
            }
        }

        // Crisp subtle outer 1px metallic rim border on frameless window
        dl->AddRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), IM_COL32(255, 255, 255, 22), 0.0f, 0, 1.0f);
    }

    void RenderTopNavChrome(float scale, HWND hwnd, bool &hoverInteractOut)
    {
        hoverInteractOut = false;
        const float barH = 58.0f * scale;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();

        dl->AddLine(ImVec2(wp.x + 36.0f * scale, wp.y + barH),
                    ImVec2(wp.x + ws.x - 36.0f * scale, wp.y + barH),
                    IM_COL32(255, 255, 255, 18), 1.0f);

        // Brand mark on far left
        float xCursor = wp.x + 36.0f * scale;
        if (g_texIcon.srv)
        {
            const float isz = 26.0f * scale;
            const ImVec2 ip0(xCursor, wp.y + (barH - isz) * 0.5f);
            dl->AddImageRounded(reinterpret_cast<ImTextureID>(g_texIcon.srv), ip0, ImVec2(ip0.x + isz, ip0.y + isz),
                                ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 5.0f * scale);
            xCursor += isz + 12.0f * scale;
        }
        if (g_fontEyebrow) ImGui::PushFont(g_fontEyebrow);
        const char *brandTxt = "BASARA 2: HEROES";
        const ImVec2 bsz = ImGui::CalcTextSize(brandTxt);
        dl->AddText(ImVec2(xCursor, wp.y + (barH - bsz.y) * 0.5f), V4Alpha(Pal::Ivory, 0.85f), brandTxt);
        xCursor += bsz.x + 42.0f * scale;
        if (g_fontEyebrow) ImGui::PopFont();

        // Editorial horizontal text tabs (clean, tracked, hairline gold indicator)
        struct NavSpec { const char *idTxt; const char *enTxt; };
        constexpr NavSpec kNavs[5] = {
            {"MAIN", "PLAY"},
            {"PENGATURAN", "SETTINGS"},
            {"KONTROL", "CONTROLS"},
            {"SAVE DATA", "SAVE DATA"},
            {"SISTEM", "SYSTEM"},
        };

        if (g_fontSemi) ImGui::PushFont(g_fontSemi);
        for (int i = 0; i < 5; ++i)
        {
            const char *lbl = T(kNavs[i].idTxt, kNavs[i].enTxt);
            const ImVec2 tsz = ImGui::CalcTextSize(lbl);
            const float hitW = tsz.x + 22.0f * scale;
            const ImVec2 b0(xCursor, wp.y + 8.0f * scale);
            const ImVec2 b1(xCursor + hitW, wp.y + barH - 2.0f * scale);

            ImGui::SetCursorScreenPos(b0);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##nav", ImVec2(hitW, b1.y - b0.y));
            const bool hov = ImGui::IsItemHovered();
            if (hov) hoverInteractOut = true;
            if (ImGui::IsItemClicked())
            {
                g_app.activeTab = i;
                g_app.rebindAction = -1;
            }
            const bool active = (g_app.activeTab == i);
            dl->AddText(ImVec2(xCursor + 11.0f * scale, wp.y + (barH - tsz.y) * 0.5f),
                        active ? V4ToU32(Pal::Ivory) : (hov ? V4Alpha(Pal::Ivory, 0.85f) : V4ToU32(Pal::Muted)),
                        lbl);
            if (active)
            {
                dl->AddRectFilled(ImVec2(xCursor + 11.0f * scale, wp.y + barH - 2.5f * scale),
                                  ImVec2(xCursor + 11.0f * scale + tsz.x, wp.y + barH),
                                  V4ToU32(Pal::Gold), 1.0f);
            }
            ImGui::PopID();
            xCursor += hitW + 10.0f * scale;
        }
        if (g_fontSemi) ImGui::PopFont();

        // Top Right: Language Pill + Frameless Window Controls (Minimize, Close)
        const float btnSz = 32.0f * scale;
        const float closeX = wp.x + ws.x - 20.0f * scale - btnSz;
        const float minX = closeX - btnSz - 6.0f * scale;
        const float langW = 60.0f * scale;
        const float langX = minX - langW - 14.0f * scale;
        const float topY = wp.y + (barH - btnSz) * 0.5f;

        // Language toggle
        {
            ImGui::SetCursorScreenPos(ImVec2(langX, topY));
            ImGui::InvisibleButton("##lang", ImVec2(langW, btnSz));
            const bool hov = ImGui::IsItemHovered();
            if (hov) hoverInteractOut = true;
            if (ImGui::IsItemClicked())
            {
                g_langId = !g_langId;
                g_app.ini.Set("ui_language", g_langId ? "id" : "en");
                g_app.ini.Save(g_app.iniPath);
                g_app.SavePrefs();
            }
            dl->AddRectFilled(ImVec2(langX, topY), ImVec2(langX + langW, topY + btnSz),
                              hov ? IM_COL32(255, 255, 255, 20) : IM_COL32(255, 255, 255, 10), 4.0f * g_dpiScale);
            if (g_fontSmall) ImGui::PushFont(g_fontSmall);
            char lbuf[24];
            std::snprintf(lbuf, sizeof(lbuf), "%s %s", IC_GLOBE, g_langId ? "ID" : "EN");
            const ImVec2 lsz = ImGui::CalcTextSize(lbuf);
            dl->AddText(ImVec2(langX + (langW - lsz.x) * 0.5f, topY + (btnSz - lsz.y) * 0.5f),
                        V4ToU32(Pal::Ivory), lbuf);
            if (g_fontSmall) ImGui::PopFont();
        }

        // Minimize
        {
            ImGui::SetCursorScreenPos(ImVec2(minX, topY));
            ImGui::InvisibleButton("##win_min", ImVec2(btnSz, btnSz));
            const bool hov = ImGui::IsItemHovered();
            if (hov) hoverInteractOut = true;
            if (ImGui::IsItemClicked()) ShowWindow(hwnd, SW_MINIMIZE);
            if (hov) dl->AddRectFilled(ImVec2(minX, topY), ImVec2(minX + btnSz, topY + btnSz), IM_COL32(255, 255, 255, 22), 4.0f * g_dpiScale);
            if (g_fontSmall) ImGui::PushFont(g_fontSmall);
            const ImVec2 isz = ImGui::CalcTextSize(IC_MINIMIZE);
            dl->AddText(ImVec2(minX + (btnSz - isz.x) * 0.5f, topY + (btnSz - isz.y) * 0.5f), V4ToU32(Pal::Ivory), IC_MINIMIZE);
            if (g_fontSmall) ImGui::PopFont();
        }

        // Close
        {
            ImGui::SetCursorScreenPos(ImVec2(closeX, topY));
            ImGui::InvisibleButton("##win_cls", ImVec2(btnSz, btnSz));
            const bool hov = ImGui::IsItemHovered();
            if (hov) hoverInteractOut = true;
            if (ImGui::IsItemClicked()) PostMessageW(hwnd, WM_CLOSE, 0, 0);
            if (hov) dl->AddRectFilled(ImVec2(closeX, topY), ImVec2(closeX + btnSz, topY + btnSz), V4ToU32(Pal::Crimson), 4.0f * g_dpiScale);
            if (g_fontSmall) ImGui::PushFont(g_fontSmall);
            const ImVec2 isz = ImGui::CalcTextSize(IC_CLOSE);
            dl->AddText(ImVec2(closeX + (btnSz - isz.x) * 0.5f, topY + (btnSz - isz.y) * 0.5f), V4ToU32(Pal::Ivory), IC_CLOSE);
            if (g_fontSmall) ImGui::PopFont();
        }
    }

    // Helper for wide-tracked uppercase AAA display text
    void DrawTrackedText(ImDrawList *dl, ImFont *font, float fontSize, ImVec2 pos, ImU32 col, const char *text, float trackingPx)
    {
        float x = pos.x;
        const char *p = text;
        while (*p)
        {
            const unsigned char u0 = static_cast<unsigned char>(*p);
            int len = 1;
            if ((u0 & 0xE0u) == 0xC0u && p[1]) len = 2;
            else if ((u0 & 0xF0u) == 0xE0u && p[1] && p[2]) len = 3;
            else if ((u0 & 0xF8u) == 0xF0u && p[1] && p[2] && p[3]) len = 4;
            char utf8[8]{};
            std::memcpy(utf8, p, static_cast<size_t>(len));
            dl->AddText(font, fontSize, ImVec2(x, pos.y), col, utf8);
            const ImVec2 csz = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, utf8);
            x += csz.x + trackingPx;
            p += len;
        }
    }

    void RenderHeroStage(float scale)
    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();

        const float leftX = wp.x + 56.0f * scale;
        const float colW = 540.0f * scale;
        float y = wp.y + ws.y - 306.0f * scale;

        // 1. Archival release metadata
        if (g_fontEyebrow)
        {
            const char *eye = "CAPCOM  \xC2\xB7  2007  \xC2\xB7  SLPM-66848";
            DrawTrackedText(dl, g_fontEyebrow, g_fontEyebrow->LegacySize, ImVec2(leftX, y), V4ToU32(Pal::Gold), eye, 1.6f * scale);
            y += 28.0f * scale;
        }

        // 2. Game title + subtitle with hairline gold rule
        if (g_fontHeroBig)
        {
            dl->AddText(g_fontHeroBig, g_fontHeroBig->LegacySize, ImVec2(leftX + 1.0f, y + 2.0f),
                        IM_COL32(0, 0, 0, 160), "SENGOKU BASARA 2");
            dl->AddText(g_fontHeroBig, g_fontHeroBig->LegacySize, ImVec2(leftX, y),
                        V4ToU32(Pal::Ivory), "SENGOKU BASARA 2");
            y += 50.0f * scale;
        }

        if (g_fontHeroSub)
        {
            DrawTrackedText(dl, g_fontHeroSub, g_fontHeroSub->LegacySize, ImVec2(leftX + 2.0f, y),
                            V4ToU32(Pal::GoldBright), "HEROES  \xC2\xB7  EIYUU GAIDEN", 3.4f * scale);
            y += 30.0f * scale;
            dl->AddRectFilled(ImVec2(leftX, y), ImVec2(leftX + 54.0f * scale, y + 2.5f * scale), V4ToU32(Pal::Crimson));
            dl->AddRectFilled(ImVec2(leftX + 58.0f * scale, y + 1.0f), ImVec2(leftX + 290.0f * scale, y + 2.0f),
                              IM_COL32(217, 174, 87, 90));
            y += 22.0f * scale;
        }

        // 3. Active configuration summary line
        {
            const int gsMode = g_app.ini.Int("pcsx2_gs", 0);
            const char *rend = (gsMode == 1) ? "Vulkan" : ((gsMode == 2) ? "Software" : "OpenGL");
            char specLine[192];
            std::snprintf(specLine, sizeof(specLine), "%dp (%.1fx)   \xC2\xB7   %s   \xC2\xB7   %s   \xC2\xB7   %s   \xC2\xB7   %zu %s",
                          int(448.0f * g_app.ini.Float("upscale", 2.0f)),
                          g_app.ini.Float("upscale", 2.0f),
                          rend,
                          g_app.ini.Get("aspect", "16:9").c_str(),
                          g_app.ini.Flag("vsync", true) ? "VSync" : "VSync Off",
                          g_app.saveFiles.size(),
                          T("Save", "Saves"));
            if (g_fontMono) ImGui::PushFont(g_fontMono);
            dl->AddText(ImVec2(leftX, y), V4ToU32(Pal::Muted), specLine);
            if (g_fontMono) ImGui::PopFont();
            y += 30.0f * scale;
        }

        // 4. Action Dock: Play CTA + Preset Selector + Settings Shortcut
        const float ctaW = 216.0f * scale;
        const float ctaH = 54.0f * scale;
        const bool running = g_app.IsGameRunning();

        // Primary CTA button
        {
            const ImVec2 b0(leftX, y);
            const ImVec2 b1(b0.x + ctaW, b0.y + ctaH);
            ImGui::SetCursorScreenPos(b0);
            ImGui::InvisibleButton("##cta_play", ImVec2(ctaW, ctaH));
            const bool hov = ImGui::IsItemHovered();
            const bool act = ImGui::IsItemActive();
            if (ImGui::IsItemClicked())
            {
                if (running) g_app.StopGame();
                else g_app.LaunchGame();
            }

            // Soft crimson underglow shadow
            dl->AddRectFilled(ImVec2(b0.x - 4.0f, b0.y + 4.0f), ImVec2(b1.x + 4.0f, b1.y + 8.0f),
                              IM_COL32(198, 34, 41, hov ? 75 : 40), 8.0f * scale);
            const ImU32 fillCol = running
                                      ? (hov ? IM_COL32(150, 62, 30, 255) : IM_COL32(115, 45, 24, 255))
                                      : V4ToU32(act ? Pal::CrimsonDown : (hov ? Pal::CrimsonHover : Pal::Crimson));
            dl->AddRectFilled(b0, b1, fillCol, 4.0f * g_dpiScale);
            // crisp specular top highlight line
            dl->AddLine(ImVec2(b0.x + 4.0f, b0.y + 1.0f), ImVec2(b1.x - 4.0f, b0.y + 1.0f),
                        IM_COL32(255, 220, 200, 110), 1.0f);
            dl->AddRect(b0, b1, IM_COL32(238, 198, 111, hov ? 140 : 65), 4.0f * g_dpiScale);

            if (g_fontCta) ImGui::PushFont(g_fontCta);
            char ctaTxt[64];
            std::snprintf(ctaTxt, sizeof(ctaTxt), "%s   %s",
                          running ? IC_STOP : IC_PLAY,
                          running ? T("HENTIKAN", "STOP") : T("MULAI", "PLAY"));
            const ImVec2 tsz = ImGui::CalcTextSize(ctaTxt);
            dl->AddText(ImVec2(b0.x + (ctaW - tsz.x) * 0.5f, b0.y + (ctaH - tsz.y) * 0.5f),
                        V4ToU32(Pal::Ivory), ctaTxt);
            if (g_fontCta) ImGui::PopFont();
        }

        // Compact Smoked-Glass Preset Selector next to Play CTA
        const float preW = 196.0f * scale;
        const float preX = leftX + ctaW + 12.0f * scale;
        {
            const ImVec2 p0(preX, y);
            const ImVec2 p1(p0.x + preW, p0.y + ctaH);
            ImGui::SetCursorScreenPos(p0);
            ImGui::InvisibleButton("##preset_btn", ImVec2(preW, ctaH));
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) ImGui::OpenPopup("##PresetPopup");

            dl->AddRectFilled(p0, p1, hov ? IM_COL32(26, 30, 40, 235) : IM_COL32(16, 19, 26, 215), 4.0f * g_dpiScale);
            dl->AddRect(p0, p1, hov ? V4Alpha(Pal::Gold, 0.75f) : IM_COL32(255, 255, 255, 38), 4.0f * g_dpiScale);

            if (g_fontEyebrow) ImGui::PushFont(g_fontEyebrow);
            dl->AddText(ImVec2(p0.x + 14.0f * scale, p0.y + 9.0f * scale), V4ToU32(Pal::Muted),
                        T("PRESET GRAFIS", "GRAPHICS PRESET"));
            if (g_fontEyebrow) ImGui::PopFont();
            if (g_fontSemi) ImGui::PushFont(g_fontSemi);
            dl->AddText(ImVec2(p0.x + 14.0f * scale, p0.y + 26.0f * scale), V4ToU32(Pal::Ivory), g_app.CurrentPresetLabel());
            dl->AddText(ImVec2(p1.x - 24.0f * scale, p0.y + 27.0f * scale), V4ToU32(Pal::Gold), IC_CHEVDOWN);
            if (g_fontSemi) ImGui::PopFont();

            if (ImGui::BeginPopup("##PresetPopup"))
            {
                const char *opts[4] = {
                    T("Ringan  — Laptop / iGPU (1x, 60 FPS stabil)", "Light  — Laptop / iGPU (1x, smooth 60 FPS)"),
                    T("Seimbang  — Enteng & jernih (2x, efek ringan)", "Balanced  — Smooth & clear (2x, light FX)"),
                    T("HD Remaster  — PC Gaming (3x, bayangan & bloom)", "HD Remaster  — Gaming PC (3x, shadows & bloom)"),
                    T("Ultra  — GPU Kuat (4x, semua efek maksimal)", "Ultra  — High-End GPU (4x, all FX maxed)"),
                };
                for (int i = 0; i < 4; ++i)
                {
                    const bool cur = (g_app.CurrentPresetIdx() == i);
                    if (ImGui::MenuItem(opts[i], nullptr, cur)) g_app.ApplyQualityPreset(i);
                }
                ImGui::Separator();
                ImGui::TextDisabled("%s: %s", T("GPU terdeteksi", "Detected GPU"), g_app.gpuName.c_str());
                if (g_app.isIntegratedGpu)
                    ImGui::TextColored(Pal::Gold, "%s", T("Tips: GPU terintegrasi -> pilih Ringan biar anti lag.", "Tip: Integrated GPU -> pick Light for smooth FPS."));
                char autoLbl[96];
                std::snprintf(autoLbl, sizeof(autoLbl), "%s  %s (%d Core, %.0f GB)",
                              IC_REFRESH, T("Deteksi Otomatis", "Auto-Detect"), g_app.cpuCores, g_app.ramGb);
                if (ImGui::MenuItem(autoLbl)) g_app.AutoTuneForPc();
                ImGui::EndPopup();
            }
        }

        // Settings quick icon button
        const float setX = preX + preW + 10.0f * scale;
        {
            const ImVec2 s0(setX, y);
            const ImVec2 s1(s0.x + ctaH, s0.y + ctaH);
            ImGui::SetCursorScreenPos(s0);
            ImGui::InvisibleButton("##quick_set", ImVec2(ctaH, ctaH));
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) g_app.activeTab = 1;
            if (hov) ImGui::SetTooltip("%s", T("Pengaturan", "Settings"));
            dl->AddRectFilled(s0, s1, hov ? IM_COL32(26, 30, 40, 235) : IM_COL32(16, 19, 26, 215), 4.0f * g_dpiScale);
            dl->AddRect(s0, s1, hov ? V4Alpha(Pal::Gold, 0.75f) : IM_COL32(255, 255, 255, 38), 4.0f * g_dpiScale);
            if (g_fontCta) ImGui::PushFont(g_fontCta);
            const ImVec2 gsz = ImGui::CalcTextSize(IC_SETTINGS);
            dl->AddText(ImVec2(s0.x + (ctaH - gsz.x) * 0.5f, s0.y + (ctaH - gsz.y) * 0.5f),
                        V4ToU32(hov ? Pal::GoldBright : Pal::Ivory), IC_SETTINGS);
            if (g_fontCta) ImGui::PopFont();
        }

        // 6. Quiet bottom status / safe mode / open folder row
        y += ctaH + 18.0f * scale;
        const float rowY = y;
        // Inline compact toggle "Mode Aman 4:3"
        {
            const float box = 15.0f * scale;
            const ImVec2 cb0(leftX, rowY + 2.0f * scale);
            const ImVec2 cb1(cb0.x + 150.0f * scale, rowY + 22.0f * scale);
            ImGui::SetCursorScreenPos(cb0);
            ImGui::InvisibleButton("##safe_mode", ImVec2(148.0f * scale, 22.0f * scale));
            if (ImGui::IsItemClicked()) g_app.safeMode = !g_app.safeMode;
            dl->AddRect(cb0, ImVec2(cb0.x + box, cb0.y + box),
                        g_app.safeMode ? V4ToU32(Pal::Gold) : IM_COL32(255, 255, 255, 90), 3.0f * g_dpiScale);
            if (g_app.safeMode)
                dl->AddRectFilled(ImVec2(cb0.x + 3.0f, cb0.y + 3.0f), ImVec2(cb0.x + box - 3.0f, cb0.y + box - 3.0f),
                                  V4ToU32(Pal::Gold), 1.5f);
            if (g_fontSmall) ImGui::PushFont(g_fontSmall);
            dl->AddText(ImVec2(cb0.x + box + 8.0f * scale, rowY + 1.0f * scale), V4ToU32(Pal::Muted),
                        T("Mode Aman (4:3)", "Safe Mode (4:3)"));
            if (g_fontSmall) ImGui::PopFont();
        }

        // Folder link
        {
            const float fx = leftX + 158.0f * scale;
            ImGui::SetCursorScreenPos(ImVec2(fx, rowY));
            ImGui::InvisibleButton("##open_dir", ImVec2(145.0f * scale, 22.0f * scale));
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked())
                ShellExecuteW(nullptr, L"open", g_app.root.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            if (g_fontSmall) ImGui::PushFont(g_fontSmall);
            char ftxt[64];
            std::snprintf(ftxt, sizeof(ftxt), "%s  %s", IC_FOLDER, T("Folder Game", "Game Folder"));
            dl->AddText(ImVec2(fx, rowY + 1.0f * scale), V4ToU32(hov ? Pal::GoldBright : Pal::Muted), ftxt);
            if (g_fontSmall) ImGui::PopFont();
        }

        // Live green/red status dot + message
        {
            const float sx = leftX + 308.0f * scale;
            const ImVec4 dotCol = g_app.statusIsError ? Pal::Red : (running ? Pal::Gold : Pal::Green);
            dl->AddCircleFilled(ImVec2(sx, rowY + 9.0f * scale), 3.5f * scale, V4ToU32(dotCol));
            if (g_fontSmall) ImGui::PushFont(g_fontSmall);
            dl->AddText(ImVec2(sx + 10.0f * scale, rowY + 1.0f * scale),
                        V4ToU32(g_app.statusIsError ? Pal::Red : Pal::Muted), g_app.statusMsg.c_str());
            if (g_fontSmall) ImGui::PopFont();
        }

        // 7. Attribution & community links
        {
            const float creditY = rowY + 28.0f * scale;
            if (g_fontSmall) ImGui::PushFont(g_fontSmall);
            const char *prefixTxt = T("Translated by krixsan (Gratis / Dilarang Dijual)   \xC2\xB7   ",
                                      "Translated by krixsan (Free / Not for Sale)   \xC2\xB7   ");
            const ImVec2 prefixSz = ImGui::CalcTextSize(prefixTxt);
            dl->AddText(ImVec2(leftX, creditY), V4ToU32(Pal::Muted), prefixTxt);

            float linkX = leftX + prefixSz.x;
            const char *dcTxt = "Discord";
            const ImVec2 dcSz = ImGui::CalcTextSize(dcTxt);
            ImGui::SetCursorScreenPos(ImVec2(linkX, creditY));
            ImGui::InvisibleButton("##hero_dc", ImVec2(dcSz.x, 20.0f * scale));
            const bool dcHov = ImGui::IsItemHovered();
            if (dcHov) ImGui::SetTooltip("https://discord.gg/xfsFZ8ncz");
            if (ImGui::IsItemClicked())
                ShellExecuteW(nullptr, L"open", L"https://discord.gg/xfsFZ8ncz", nullptr, nullptr, SW_SHOWNORMAL);
            dl->AddText(ImVec2(linkX, creditY), V4ToU32(dcHov ? Pal::GoldBright : Pal::Gold), dcTxt);
            if (dcHov)
                dl->AddLine(ImVec2(linkX, creditY + dcSz.y + 1.0f), ImVec2(linkX + dcSz.x, creditY + dcSz.y + 1.0f),
                            V4ToU32(Pal::GoldBright), 1.0f);

            linkX += dcSz.x;
            const char *sepTxt = "   \xC2\xB7   ";
            const ImVec2 sepSz = ImGui::CalcTextSize(sepTxt);
            dl->AddText(ImVec2(linkX, creditY), V4ToU32(Pal::Muted), sepTxt);

            linkX += sepSz.x;
            const char *trkTxt = "Trakteer";
            const ImVec2 trkSz = ImGui::CalcTextSize(trkTxt);
            ImGui::SetCursorScreenPos(ImVec2(linkX, creditY));
            ImGui::InvisibleButton("##hero_trk", ImVec2(trkSz.x, 20.0f * scale));
            const bool trkHov = ImGui::IsItemHovered();
            if (trkHov) ImGui::SetTooltip("https://trakteer.id/krixsan");
            if (ImGui::IsItemClicked())
                ShellExecuteW(nullptr, L"open", L"https://trakteer.id/krixsan", nullptr, nullptr, SW_SHOWNORMAL);
            dl->AddText(ImVec2(linkX, creditY), V4ToU32(trkHov ? Pal::GoldBright : Pal::Gold), trkTxt);
            if (trkHov)
                dl->AddLine(ImVec2(linkX, creditY + trkSz.y + 1.0f), ImVec2(linkX + trkSz.x, creditY + trkSz.y + 1.0f),
                            V4ToU32(Pal::GoldBright), 1.0f);

            if (g_fontSmall) ImGui::PopFont();
        }
        (void)colW;
    }

    void RenderSettingsOverlay(float scale)
    {
        bool changed = false;
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        const float topOff = 78.0f * scale;
        const float padX = 56.0f * scale;
        const float leftRailW = 210.0f * scale;

        // Left category rail
        ImGui::SetCursorScreenPos(ImVec2(wp.x + padX, wp.y + topOff));
        ImGui::BeginChild("SetRail", ImVec2(leftRailW, ws.y - topOff - 36.0f * scale), 0, ImGuiWindowFlags_NoScrollbar);
        {
            const char *cats[5] = {
                T("Layar", "Display"),
                T("Grafis", "Graphics"),
                "Audio",
                T("Mod & Subtitle", "Mods & Subtitles"),
                T("Lanjutan", "Advanced"),
            };
            ImDrawList *dl = ImGui::GetWindowDrawList();
            if (g_fontEyebrow) ImGui::PushFont(g_fontEyebrow);
            dl->AddText(ImGui::GetCursorScreenPos(), V4ToU32(Pal::Gold), T("KATEGORI", "CATEGORIES"));
            if (g_fontEyebrow) ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, 22.0f * scale));

            if (g_fontSemi) ImGui::PushFont(g_fontSemi);
            for (int i = 0; i < 5; ++i)
            {
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const ImVec2 p1(p0.x + leftRailW - 14.0f * scale, p0.y + 38.0f * scale);
                ImGui::PushID(i);
                ImGui::InvisibleButton("##cat", ImVec2(p1.x - p0.x, p1.y - p0.y));
                const bool hov = ImGui::IsItemHovered();
                if (ImGui::IsItemClicked()) g_app.settingsCat = i;
                const bool act = (g_app.settingsCat == i);
                if (act)
                {
                    dl->AddRectFilled(p0, p1, IM_COL32(217, 174, 87, 26), 4.0f * g_dpiScale);
                    dl->AddRectFilled(ImVec2(p0.x, p0.y + 6.0f), ImVec2(p0.x + 3.0f * scale, p1.y - 6.0f), V4ToU32(Pal::Gold), 1.5f);
                }
                else if (hov)
                {
                    dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 12), 4.0f * g_dpiScale);
                }
                dl->AddText(ImVec2(p0.x + 14.0f * scale, p0.y + (38.0f * scale - ImGui::GetFontSize()) * 0.5f),
                            V4ToU32(act ? Pal::Ivory : (hov ? Pal::Ivory : Pal::Muted)), cats[i]);
                ImGui::PopID();
            }
            if (g_fontSemi) ImGui::PopFont();

            ImGui::Dummy(ImVec2(0, 26.0f * scale));
            if (AaaActionBtn("restore_set", T("Reset Default", "Reset Defaults"), leftRailW - 14.0f * scale, 34.0f * scale))
            {
                g_app.ini.ResetDefaults();
                changed = true;
                g_app.SetStatus(T("Pengaturan di-reset.", "Defaults restored."));
            }
        }
        ImGui::EndChild();

        // Right precision controls area
        const float contentX = wp.x + padX + leftRailW + 32.0f * scale;
        const float contentW = ws.x - padX * 2.0f - leftRailW - 32.0f * scale;
        ImGui::SetCursorScreenPos(ImVec2(contentX, wp.y + topOff));
        ImGui::BeginChild("SetBody", ImVec2(contentW, ws.y - topOff - 36.0f * scale), 0, 0);
        {
            const float rowW = contentW - 16.0f * scale;
            if (g_app.settingsCat == 0)
            {
                DrawSectionEyebrow(T("TAMPILAN", "DISPLAY"), rowW);

                int gsMode = g_app.ini.Int("pcsx2_gs", 0);
                const char *rendItems[] = {"OpenGL", "Vulkan", "Software"};
                if (AaaSegmentedRow("rend", "Renderer", &gsMode, rendItems, 3, rowW))
                { g_app.ini.SetInt("pcsx2_gs", gsMode); changed = true; }

                const char *aspVals[] = {"4:3", "16:9", "fill", "21:9"};
                const char *aspLbls[] = {"4:3", "16:9", T("Penuh", "Stretch"), "21:9"};
                const std::string curAsp = Lower(g_app.ini.Get("aspect", "16:9"));
                int aspIdx = (curAsp == "16:9") ? 1 : ((curAsp == "fill") ? 2 : ((curAsp == "21:9") ? 3 : 0));
                if (AaaSegmentedRow("asp", T("Rasio Layar", "Aspect Ratio"), &aspIdx, aspLbls, 4, rowW))
                { g_app.ini.Set("aspect", aspVals[aspIdx]); changed = true; }

                const float upVals[] = {0.5f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 8.0f};
                const char *upLbls[] = {"0.5x", "1x", "2x", "3x", "4x", "5x", "6x", "8x"};
                float curUp = g_app.ini.Float("upscale", 2.0f);
                int upIdx = 2;
                for (int i = 0; i < 8; ++i) if (std::abs(curUp - upVals[i]) < 0.25f) upIdx = i;
                if (AaaSegmentedRow("up", T("Skala Resolusi", "Resolution Scale"), &upIdx, upLbls, 8, rowW))
                { g_app.ini.SetFloat("upscale", upVals[upIdx], 1); changed = true; }

                ImGui::Dummy(ImVec2(0, 14.0f * scale));
                DrawSectionEyebrow(T("JENDELA & KAMERA", "WINDOW & CAMERA"), rowW);

                bool full = g_app.ini.Flag("fullscreen", true);
                if (AaaToggleRow("full", T("Layar Penuh (Borderless)", "Borderless Fullscreen"), nullptr, &full, rowW))
                { g_app.ini.SetBool("fullscreen", full); changed = true; }

                bool vs = g_app.ini.Flag("vsync", true);
                if (AaaToggleRow("vs", "VSync (60 Hz)",
                                 T("Sinkronkan frame rate dengan kecepatan asli PS2", "Sync frame rate to native 60 Hz timing"), &vs, rowW))
                { g_app.ini.SetBool("vsync", vs); changed = true; }

                bool ws3d = g_app.ini.Flag("true_widescreen_3d", true);
                if (AaaToggleRow("ws3d", T("Widescreen 3D (Hor+)", "3D Widescreen (Hor+)"),
                                 T("Perluas sudut pandang kamera 3D di layar lebar", "Expand 3D camera FOV on widescreen displays"), &ws3d, rowW))
                { g_app.ini.SetBool("true_widescreen_3d", ws3d); changed = true; }

                bool hud43 = g_app.ini.Flag("keep_hud_43", true);
                if (AaaToggleRow("hud43", T("HUD 4:3 Proporsional", "Proportional 4:3 HUD"),
                                 T("Jaga proporsi elemen 2D dan menu agar tidak melebar", "Prevent 2D HUD and menus from stretching"), &hud43, rowW))
                { g_app.ini.SetBool("keep_hud_43", hud43); changed = true; }

                bool fmvBlur = g_app.ini.Flag("fmv_blur_sidebars", true);
                if (AaaToggleRow("fmvb", T("Sidebar Blur Cutscene FMV 4:3", "Blurred 4:3 FMV Sidebars"),
                                 T("Jaga cutscene video di 4:3 dengan latar samping blur", "Keep video cutscenes 4:3 with soft ambient sidebars"), &fmvBlur, rowW))
                { g_app.ini.SetBool("fmv_blur_sidebars", fmvBlur); changed = true; }

                int camFov = std::clamp(g_app.ini.Int("camera_fov", 100), 85, 135);
                if (AaaSliderIntRow("cfov", T("Sudut Pandang Kamera (FOV)", "Camera Field of View (FOV)"), &camFov, 85, 135, "%d%%", rowW))
                { g_app.ini.SetInt("camera_fov", camFov); changed = true; }

                bool pm = g_app.ini.Flag("pause_on_menu", true);
                if (AaaToggleRow("pm", T("Jeda Game Saat Buka Overlay (F1)", "Pause Game When Overlay Opens (F1)"), nullptr, &pm, rowW))
                { g_app.ini.SetBool("pause_on_menu", pm); changed = true; }
            }
            else if (g_app.settingsCat == 1)
            {
                DrawSectionEyebrow(T("KUALITAS GAMBAR", "IMAGE QUALITY"), rowW);

                const int afVals[] = {0, 2, 4, 8, 16};
                const char *afLbls[] = {"Off", "2x", "4x", "8x", "16x"};
                const int curAf = g_app.ini.Int("anisotropy", 4);
                int afIdx = 0;
                for (int i = 0; i < 5; ++i) if (curAf >= afVals[i]) afIdx = i;
                if (AaaSegmentedRow("af", "Anisotropic Filtering", &afIdx, afLbls, 5, rowW))
                { g_app.ini.SetInt("anisotropy", afVals[afIdx]); changed = true; }

                float cas = g_app.ini.Float("cas_sharpen", 0.0f);
                if (AaaSliderFloatRow("cas", T("Ketajaman (CAS)", "Sharpening (CAS)"), &cas, 0.0f, 1.0f, "%.2f", rowW))
                { g_app.ini.SetFloat("cas_sharpen", cas, 2); changed = true; }

                bool fxaa = g_app.ini.Flag("fxaa", false);
                if (AaaToggleRow("fxaa", "FXAA", nullptr, &fxaa, rowW))
                { g_app.ini.SetBool("fxaa", fxaa); changed = true; }

                bool bloom = g_app.ini.Flag("half_pixel_bloom", true);
                if (AaaToggleRow("bloom", "Half-Pixel Offset Fix",
                                 T("Perbaiki posisi bloom dan bayangan saat upscale", "Align PS2 bloom and shadow passes when upscaled"), &bloom, rowW))
                { g_app.ini.SetBool("half_pixel_bloom", bloom); changed = true; }

                bool repTex = g_app.ini.Flag("load_replacement_textures", false);
                if (AaaToggleRow("reptex", T("Tekstur Kustom (textures/)", "Custom Textures (textures/)"), nullptr, &repTex, rowW))
                { g_app.ini.SetBool("load_replacement_textures", repTex); changed = true; }

                int postP = std::clamp(g_app.ini.Int("post_preset", 0), 0, 3);
                const char *postItems[] = {T("Standar", "Default"), T("Kontras", "Contrast"), "CRT", T("Klasik", "Classic")};
                if (AaaSegmentedRow("postp", T("Filter Layar", "Screen Filter"), &postP, postItems, 4, rowW))
                { g_app.ini.SetInt("post_preset", postP); changed = true; }

                int pFilter = std::clamp(g_app.ini.Int("present_filter", 1), 0, 2);
                const char *pfItems[] = {"Bilinear", "Lanczos", "FSR1"};
                if (AaaSegmentedRow("pfilt", T("Filter Skala Layar", "Present Scaling"), &pFilter, pfItems, 3, rowW))
                { g_app.ini.SetInt("present_filter", pFilter); changed = true; }

                int spUp = std::clamp(g_app.ini.Int("sprite_upscale", 0), 0, 1);
                const char *spItems[] = {T("Mati", "Off"), "Super-xBR"};
                if (AaaSegmentedRow("spup", T("Penajaman Sprite 2D", "2D Sprite Upscale"), &spUp, spItems, 2, rowW))
                { g_app.ini.SetInt("sprite_upscale", spUp); changed = true; }

                bool mip3d = g_app.ini.Flag("mipmaps_3d", true);
                if (AaaToggleRow("mip3d", T("Mipmap & Trilinear 3D", "3D Mipmaps & Trilinear"),
                                 T("Kurangi tekstur 3D berkedip saat kamera bergerak", "Reduce 3D texture shimmering in motion"), &mip3d, rowW))
                { g_app.ini.SetBool("mipmaps_3d", mip3d); changed = true; }

                int ssaoMode = std::clamp(g_app.ini.Int("ssao", 0), 0, 2);
                const char *ssaoItems[] = {T("Mati", "Off"), T("Rendah", "Low"), T("Tinggi", "High")};
                if (AaaSegmentedRow("ssao", T("Bayangan Kontak (SSAO)", "Ambient Occlusion (SSAO)"), &ssaoMode, ssaoItems, 3, rowW))
                { g_app.ini.SetInt("ssao", ssaoMode); changed = true; }

                bool hdrBloom = g_app.ini.Flag("hdr_bloom", false);
                if (AaaToggleRow("hbloom", "HDR Bloom (Dual-Kawase)",
                                 T("Pendar cahaya halus pada efek 3D tanpa mengotori HUD", "Soft glow on 3D effects before HUD passes"), &hdrBloom, rowW))
                { g_app.ini.SetBool("hdr_bloom", hdrBloom); changed = true; }

                int tmMode = std::clamp(g_app.ini.Int("tonemap", 0), 0, 2);
                const char *tmItems[] = {T("Mati", "Off"), "ACES", "Filmic"};
                if (AaaSegmentedRow("tmap", "Tone Mapping", &tmMode, tmItems, 3, rowW))
                { g_app.ini.SetInt("tonemap", tmMode); changed = true; }

                int drawDist = std::clamp(g_app.ini.Int("draw_distance", 0), 0, 2);
                const char *ddItems[] = {T("Standar", "Default"), "1.25x", "1.5x"};
                if (AaaSegmentedRow("ddist", T("Jarak Render", "Draw Distance"), &drawDist, ddItems, 3, rowW))
                { g_app.ini.SetInt("draw_distance", drawDist); changed = true; }

                bool noBlur = g_app.ini.Flag("disable_motion_blur", false);
                if (AaaToggleRow("noblur", T("Matikan Motion Blur PS2", "Disable PS2 Motion Blur"),
                                 T("Hapus efek bayangan jejak frame PS2", "Remove PS2 frame-feedback ghosting and smear"), &noBlur, rowW))
                { g_app.ini.SetBool("disable_motion_blur", noBlur); changed = true; }

                int fogMode = std::clamp(g_app.ini.Int("depth_fog", 0), 0, 2);
                const char *fogItems[] = {T("Mati", "Off"), T("Per-Stage", "Per-Stage"), T("Atmosferik", "Atmospheric")};
                if (AaaSegmentedRow("dfog", T("Kabut Kedalaman (Depth Fog)", "Atmospheric Depth Fog"), &fogMode, fogItems, 3, rowW))
                { g_app.ini.SetInt("depth_fog", fogMode); changed = true; }

                int rimMode = std::clamp(g_app.ini.Int("rim_light", 0), 0, 2);
                const char *rimItems[] = {T("Mati", "Off"), T("Halus", "Subtle"), T("Tegas", "Bold")};
                if (AaaSegmentedRow("riml", T("Cahaya Siluet 3D (Rim Light)", "3D Screen-Space Rim Light"), &rimMode, rimItems, 3, rowW))
                { g_app.ini.SetInt("rim_light", rimMode); changed = true; }

                bool wcfx = g_app.ini.Flag("water_contact_fx", false);
                if (AaaToggleRow("wcfx", T("Bayangan Kontak & Kilap Lantai", "Contact Shadow & Wet Sheen"),
                                 T("Pertajam bayangan celah sempit dan kilap permukaan datar 3D", "Enhance contact shadows and specular sheen on flat 3D ground"), &wcfx, rowW))
                { g_app.ini.SetBool("water_contact_fx", wcfx); changed = true; }

                bool vfxB = g_app.ini.Flag("vfx_bloom_boost", false);
                if (AaaToggleRow("vfxb", T("Pendar VFX Elemen (Bloom)", "Elemental VFX Bloom Boost"),
                                 T("Fokuskan HDR Bloom pada efek api/petir tanpa mencerahkan UI", "Emphasize elemental Basara/fire/lightning glow in HDR Bloom"), &vfxB, rowW))
                { g_app.ini.SetBool("vfx_bloom_boost", vfxB); changed = true; }

                bool fixZf = g_app.ini.Flag("fix_z_fighting", false);
                if (AaaToggleRow("fixz", T("Perbaikan Z-Fighting Jarak Jauh", "Fix Distant Z-Fighting"),
                                 T("Pertahankan presisi Z dan kurangi kedipan permukaan jauh", "Preserve sub-step Z precision to reduce distant shimmer"), &fixZf, rowW))
                { g_app.ini.SetBool("fix_z_fighting", fixZf); changed = true; }

                bool fPace = g_app.ini.Flag("frame_pacing", true);
                if (AaaToggleRow("fpace", T("Sinkronisasi Frame 59.94 Hz", "59.94 Hz Frame Pacing"),
                                 T("Selaraskan VBlank ke clock NTSC asli 59.94 Hz agar mulus", "Lock VBlank cadence to exact 59.94 Hz NTSC timing"), &fPace, rowW))
                { g_app.ini.SetBool("frame_pacing", fPace); changed = true; }

                ImGui::Dummy(ImVec2(0, 14.0f * scale));
                DrawSectionEyebrow(T("WARNA", "COLOR"), rowW);

                bool sb = g_app.ini.Flag("shade_boost", false);
                if (AaaToggleRow("sb", T("Koreksi Warna Manual", "Manual Color Adjustment"), nullptr, &sb, rowW))
                { g_app.ini.SetBool("shade_boost", sb); changed = true; }

                int bri = g_app.ini.Int("brightness", 50);
                if (AaaSliderIntRow("bri", T("Kecerahan", "Brightness"), &bri, 0, 100, "", rowW)) { g_app.ini.SetInt("brightness", bri); changed = true; }
                int con = g_app.ini.Int("contrast", 50);
                if (AaaSliderIntRow("con", T("Kontras", "Contrast"), &con, 0, 100, "", rowW)) { g_app.ini.SetInt("contrast", con); changed = true; }
                int sat = g_app.ini.Int("saturation", 50);
                if (AaaSliderIntRow("sat", T("Saturasi", "Saturation"), &sat, 0, 100, "", rowW)) { g_app.ini.SetInt("saturation", sat); changed = true; }
                int gam = g_app.ini.Int("gamma", 50);
                if (AaaSliderIntRow("gam", "Gamma", &gam, 10, 100, "", rowW)) { g_app.ini.SetInt("gamma", gam); changed = true; }
            }
            else if (g_app.settingsCat == 2)
            {
                DrawSectionEyebrow("AUDIO", rowW);

                int mv = int(std::round(g_app.ini.Float("master_volume", 1.0f) * 100.0f));
                if (AaaSliderIntRow("mv", T("Volume Utama", "Master Volume"), &mv, 0, 100, "%", rowW))
                { g_app.ini.SetFloat("master_volume", mv / 100.0f, 2); changed = true; }

                int bv = int(std::round(g_app.ini.Float("bgm_volume", 1.0f) * 100.0f));
                if (AaaSliderIntRow("bv", T("Musik (BGM)", "Music (BGM)"), &bv, 0, 100, "%", rowW))
                { g_app.ini.SetFloat("bgm_volume", bv / 100.0f, 2); changed = true; }

                int sv = int(std::round(g_app.ini.Float("sfx_volume", 1.0f) * 100.0f));
                if (AaaSliderIntRow("sv", T("Efek & Suara (SFX)", "Effects & Voice (SFX)"), &sv, 0, 100, "%", rowW))
                { g_app.ini.SetFloat("sfx_volume", sv / 100.0f, 2); changed = true; }
            }
            else if (g_app.settingsCat == 3)
            {
                DrawSectionEyebrow(T("BAHASA, SUBTITLE & DISCORD", "LANGUAGE, SUBTITLES & DISCORD"), rowW);

                const std::string uiStr = Lower(g_app.ini.Get("ui_language", "id"));
                int uiIdx = (uiStr == "en" || uiStr == "english" || uiStr == "2") ? 1 : 0;
                const char *uiItems[] = {"Indonesia", "English"};
                const char *uiVals[] = {"id", "en"};
                if (AaaSegmentedRow("uil", T("Bahasa Antarmuka (Launcher & F1)", "Interface Language (Launcher & F1)"), &uiIdx, uiItems, 2, rowW))
                {
                    g_app.ini.Set("ui_language", uiVals[uiIdx]);
                    g_langId = (uiIdx == 0);
                    g_app.SavePrefs();
                    changed = true;
                }

                const std::string txtStr = Lower(g_app.ini.Get("text_language", "id"));
                int txtIdx = (txtStr == "id" || txtStr == "indonesia" || txtStr == "1") ? 1 : ((txtStr == "en" || txtStr == "english" || txtStr == "2") ? 2 : 0);
                const char *txtItems[] = {T("Asli (JP)", "Original (JP)"), "Indonesia", "English"};
                const char *txtVals[] = {"jp", "id", "en"};
                if (AaaSegmentedRow("txtl", T("Bahasa Teks Game (Menu/Dialog)", "In-Game Text Language (Menu/Dialog)"), &txtIdx, txtItems, 3, rowW))
                { g_app.ini.Set("text_language", txtVals[txtIdx]); changed = true; }

                const std::string subStr = Lower(g_app.ini.Get("subtitle_lang", "id"));
                int subIdx = (subStr == "id" || subStr == "1") ? 1 : ((subStr == "en" || subStr == "2") ? 2 : 0);
                const char *subItems[] = {T("Mati", "Off"), "Indonesia", "English"};
                const char *subVals[] = {"off", "id", "en"};
                if (AaaSegmentedRow("subl", T("Bahasa Subtitle", "Subtitle Language"), &subIdx, subItems, 3, rowW))
                { g_app.ini.Set("subtitle_lang", subVals[subIdx]); changed = true; }

                bool rpc = g_app.ini.Flag("discord_rpc", false);
                if (AaaToggleRow("drpc", "Discord Rich Presence",
                                 T("Tampilkan karakter dan stage yang sedang dimainkan di Discord", "Show current character and stage on Discord"), &rpc, rowW))
                { g_app.ini.SetBool("discord_rpc", rpc); changed = true; }

                ImGui::Dummy(ImVec2(0, 8.0f * scale));
                ImGui::TextColored(Pal::Gold, "%s",
                                   T("Translated by krixsan  \xC2\xB7  Proyek fan 100% gratis (dilarang diperjualbelikan)",
                                     "Translated by krixsan  \xC2\xB7  100% free fan project (strictly not for sale)"));
                ImGui::Dummy(ImVec2(0, 4.0f * scale));
                if (AaaActionBtn("set_dc", T("Gabung Discord", "Join Discord"), 165.0f * scale, 32.0f * scale))
                    ShellExecuteW(nullptr, L"open", L"https://discord.gg/xfsFZ8ncz", nullptr, nullptr, SW_SHOWNORMAL);
                ImGui::SameLine(0, 10.0f * scale);
                if (AaaActionBtn("set_trk", "Trakteer (krixsan)", 175.0f * scale, 32.0f * scale))
                    ShellExecuteW(nullptr, L"open", L"https://trakteer.id/krixsan", nullptr, nullptr, SW_SHOWNORMAL);

                ImGui::Dummy(ImVec2(0, 14.0f * scale));
                DrawSectionEyebrow(T("DAFTAR MOD (MODS/)", "MODS (MODS/)"), rowW);

                bool modsOn = g_app.ini.Flag("mods_enabled", true);
                if (AaaToggleRow("modson", T("Aktifkan Mod", "Enable Mods"),
                                 T("Muat file dari folder mods/ tanpa mengubah data asli game", "Load files from mods/ without modifying original game archives"), &modsOn, rowW))
                { g_app.ini.SetBool("mods_enabled", modsOn); changed = true; }

                ImGui::Dummy(ImVec2(0, 8.0f * scale));
                if (AaaActionBtn("omods", T("Buka Folder mods/", "Open mods/ Folder"), 175.0f * scale, 32.0f * scale))
                {
                    std::error_code ec;
                    const fs::path modsDir = (g_app.dataRoot.empty() ? g_app.root : g_app.dataRoot) / "mods";
                    fs::create_directories(modsDir, ec);
                    ShellExecuteW(nullptr, L"open", modsDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
                ImGui::SameLine(0, 10.0f * scale);
                if (AaaActionBtn("rmods", T("Muat Ulang Daftar", "Refresh List"), 160.0f * scale, 32.0f * scale))
                    g_app.RefreshMods();

                ImGui::Dummy(ImVec2(0, 8.0f * scale));
                if (g_app.modRows.empty())
                {
                    ImGui::TextColored(Pal::Muted, "%s",
                                       T("Belum ada mod di folder mods/. Lihat mods/README.md untuk struktur folder.",
                                         "No mods found in mods/. See mods/README.md for folder layout."));
                }
                else
                {
                    for (size_t mi = 0; mi < g_app.modRows.size(); ++mi)
                    {
                        auto &m = g_app.modRows[mi];
                        const std::string id = "mod_" + m.folder;
                        if (AaaToggleRow(id.c_str(), m.name.c_str(), m.meta.empty() ? m.folder.c_str() : m.meta.c_str(), &m.enabled, rowW))
                            g_app.SaveModsState();
                    }
                }
            }
            else
            {
                DrawSectionEyebrow(T("OPSI LANJUTAN", "ADVANCED OPTIONS"), rowW);

                int blend = std::clamp(g_app.ini.Int("pcsx2_blending", 1), 0, 5);
                const char *blItems[] = {"Min", "Basic", "Med", "High", "Full", "Ultra"};
                if (AaaSegmentedRow("blend", "Blending Accuracy", &blend, blItems, 6, rowW))
                { g_app.ini.SetInt("pcsx2_blending", blend); changed = true; }

                bool dumpTex = g_app.ini.Flag("dump_textures", false);
                if (AaaToggleRow("dump", T("Dump Tekstur (textures/dumps)", "Dump Textures (textures/dumps)"), nullptr, &dumpTex, rowW))
                { g_app.ini.SetBool("dump_textures", dumpTex); changed = true; }

                bool pine = g_app.ini.Flag("pine_enabled", false);
                if (AaaToggleRow("pine", "PINE IPC Server (Port 28011)", nullptr, &pine, rowW))
                { g_app.ini.SetBool("pine_enabled", pine); changed = true; }

                bool abc = g_app.ini.Flag("auto_bug_capture", false);
                if (AaaToggleRow("abc", T("Rekam Log Bug Otomatis", "Automatic Bug Capture"),
                                 T("Simpan laporan otomatis saat crash atau stutter (tekan F9 kapan saja untuk manual)",
                                   "Save diagnostic report automatically on crash or stutter (press F9 anytime)"),
                                 &abc, rowW))
                { g_app.ini.SetBool("auto_bug_capture", abc); changed = true; }

                bool logUntr = g_app.ini.Flag("log_untranslated_strings", false);
                if (AaaToggleRow("loguntr", T("Catat Teks Belum Diterjemahkan", "Log Untranslated Strings"),
                                 T("Simpan ID teks yang belum diterjemahkan ke 04_LOGS/text_audit/",
                                   "Write missing translation message IDs to 04_LOGS/text_audit/"),
                                 &logUntr, rowW))
                { g_app.ini.SetBool("log_untranslated_strings", logUntr); changed = true; }
            }
        }
        ImGui::EndChild();

        if (changed) g_app.ini.Save(g_app.iniPath);
    }

    void RenderControlsOverlay(float scale)
    {
        bool iniChanged = false, ctrlChanged = false;
        if (g_app.rebindAction >= 0 && g_app.rebindAction < int(kControlActions.size()))
        {
            if (!g_app.rebindArmed)
            {
                if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
                    g_app.rebindArmed = true;
            }
            else
            {
                int captured = 0;
                for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
                {
                    const ImGuiKey ik = static_cast<ImGuiKey>(k);
                    if (!ImGui::IsKeyPressed(ik, false)) continue;
                    if (ik == ImGuiKey_Escape) { g_app.rebindAction = -1; g_app.rebindArmed = false; break; }
                    if (ik == ImGuiKey_Backspace || ik == ImGuiKey_Delete)
                    {
                        if (g_app.rebindSlot == 0) g_app.controls.bindings[g_app.rebindAction].primary = 0;
                        else g_app.controls.bindings[g_app.rebindAction].secondary = 0;
                        ctrlChanged = true; g_app.rebindAction = -1; g_app.rebindArmed = false; break;
                    }
                    const int rk = ImGuiKeyToRaylibKey(ik);
                    if (rk > 0) { captured = rk; break; }
                }
                if (captured == 0 && g_app.rebindAction >= 0)
                {
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) captured = -1;
                    else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) captured = -2;
                    else if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) captured = -3;
                    else if (GetAsyncKeyState(VK_XBUTTON1) & 0x8000) captured = -4;
                    else if (GetAsyncKeyState(VK_XBUTTON2) & 0x8000) captured = -5;
                    else if (ImGui::GetIO().MouseWheel > 0.2f) captured = -6;
                    else if (ImGui::GetIO().MouseWheel < -0.2f) captured = -7;
                }
                if (captured != 0 && g_app.rebindAction >= 0)
                {
                    if (g_app.rebindSlot == 0) g_app.controls.bindings[g_app.rebindAction].primary = captured;
                    else g_app.controls.bindings[g_app.rebindAction].secondary = captured;
                    ctrlChanged = true;
                    g_app.rebindAction = -1;
                    g_app.rebindArmed = false;
                }
            }
        }

        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        const float topOff = 78.0f * scale;
        const float padX = 56.0f * scale;
        const float leftW = 360.0f * scale;

        // Left: Gamepad, Stick & Presets
        ImGui::SetCursorScreenPos(ImVec2(wp.x + padX, wp.y + topOff));
        ImGui::BeginChild("CtrlLeft", ImVec2(leftW, ws.y - topOff - 36.0f * scale), 0, 0);
        {
            const float rw = leftW - 8.0f * scale;
            DrawSectionEyebrow("GAMEPAD", rw);

            if (g_fontSemi) ImGui::PushFont(g_fontSemi);
            if (g_app.connectedPads > 0)
                ImGui::TextColored(Pal::Green, "%s  %d %s", IC_CHECK, g_app.connectedPads, T("Gamepad terhubung", "Gamepad connected"));
            else
                ImGui::TextColored(Pal::Muted, "%s  %s", IC_GAMEPAD, T("Gamepad tidak terdeteksi (Keyboard aktif)", "No gamepad detected (Keyboard active)"));
            if (g_fontSemi) ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, 6.0f * scale));

            bool rumble = g_app.ini.Flag("rumble", true);
            if (AaaToggleRow("rmb", T("Getar (Rumble)", "Vibration (Rumble)"), nullptr, &rumble, rw))
            { g_app.ini.SetBool("rumble", rumble); iniChanged = true; }

            if (rumble)
            {
                int rStr = std::clamp(g_app.ini.Int("rumble_strength", 100), 10, 100);
                if (AaaSliderIntRow("rmbs", T("Kekuatan Getar", "Vibration Strength"), &rStr, 10, 100, "%d%%", rw))
                { g_app.ini.SetInt("rumble_strength", rStr); iniChanged = true; }
            }

            bool ffwd = g_app.ini.Flag("fast_forward", false);
            if (AaaToggleRow("ffwd", T("Fast-Forward Turbo (atau tahan Tab)", "Fast-Forward Turbo (or hold Tab)"), nullptr, &ffwd, rw))
            { g_app.ini.SetBool("fast_forward", ffwd); iniChanged = true; }

            int ffSpd = std::clamp(g_app.ini.Int("fast_forward_speed", 2), 2, 4);
            if (AaaSliderIntRow("ffspd", T("Kecepatan Fast-Forward", "Fast-Forward Speed"), &ffSpd, 2, 4, "%dx", rw))
            { g_app.ini.SetInt("fast_forward_speed", ffSpd); iniChanged = true; }

            bool p2 = g_app.ini.Flag("p2_first_gamepad", false);
            if (AaaToggleRow("p2", T("Gamepad 1 sebagai P2", "Gamepad 1 as P2"),
                             T("Gunakan Keyboard untuk P1 saat main berdua", "Use Keyboard for P1 in 2-player mode"), &p2, rw))
            { g_app.ini.SetBool("p2_first_gamepad", p2); iniChanged = true; }

            float dz = g_app.ini.Float("stick_deadzone", 0.08f);
            if (AaaSliderFloatRow("dz", T("Deadzone Analog", "Stick Deadzone"), &dz, 0.0f, 0.40f, "%.2f", rw))
            { g_app.ini.SetFloat("stick_deadzone", dz, 2); iniChanged = true; }

            float ss = g_app.ini.Float("stick_scale", 1.0f);
            if (AaaSliderFloatRow("ss", T("Skala Analog", "Stick Scale"), &ss, 0.50f, 2.00f, "%.2fx", rw))
            { g_app.ini.SetFloat("stick_scale", ss, 2); iniChanged = true; }

            ImGui::Dummy(ImVec2(0, 10.0f * scale));
            DrawSectionEyebrow("MOUSE", rw);

            bool mcam = g_app.ini.Flag("mouse_camera", false);
            if (AaaToggleRow("mcam", T("Gerakkan Kamera dengan Mouse", "Mouse Camera"), nullptr, &mcam, rw))
            { g_app.ini.SetBool("mouse_camera", mcam); iniChanged = true; }

            float msens = g_app.ini.Float("mouse_sensitivity", 1.0f);
            if (AaaSliderFloatRow("msens", T("Sensitivitas Mouse", "Mouse Sensitivity"), &msens, 0.10f, 3.00f, "%.2fx", rw))
            { g_app.ini.SetFloat("mouse_sensitivity", msens, 2); iniChanged = true; }

            bool minv = g_app.ini.Flag("mouse_invert_y", false);
            if (AaaToggleRow("minv", T("Balik Sumbu Y", "Invert Y-Axis"), nullptr, &minv, rw))
            { g_app.ini.SetBool("mouse_invert_y", minv); iniChanged = true; }

            ImGui::Dummy(ImVec2(0, 10.0f * scale));
            DrawSectionEyebrow(T("BANTUAN INPUT", "INPUT ASSIST"), rw);

            if (AaaToggleRow("mash", T("Tekan Berulang (Turbo)", "Turbo Repeat"),
                             T("Ulangi input otomatis selama tombol ditahan", "Repeat button input while held"),
                             &g_app.controls.holdMashEnabled, rw))
            {
                if (g_app.controls.holdMashEnabled && g_app.controls.holdMashMask == 0u)
                    g_app.controls.holdMashMask = 0x8000u; // Default to Square (Normal Attack)
                ctrlChanged = true;
            }

            if (AaaSliderIntRow("mhz", T("Kecepatan Ulang", "Repeat Rate"), &g_app.controls.holdMashHz, 8, 20, " Hz", rw))
                ctrlChanged = true;

            if (g_app.controls.holdMashEnabled)
            {
                struct MashBtn { const char *id; const char *lblId; const char *lblEn; uint16_t mask; };
                constexpr MashBtn kMashBtns[4] = {
                    {"mb_sq", "Kotak", "Square", 0x8000u},
                    {"mb_tr", "Segitiga", "Triangle", 0x1000u},
                    {"mb_cr", "Silang", "Cross", 0x4000u},
                    {"mb_ci", "Lingkaran", "Circle", 0x2000u},
                };
                ImGui::Dummy(ImVec2(0, 4.0f * scale));
                const float pillW = (rw - 18.0f * scale) / 4.0f;
                for (int bi = 0; bi < 4; ++bi)
                {
                    if (bi > 0) ImGui::SameLine(0, 6.0f * scale);
                    const bool on = (g_app.controls.holdMashMask & kMashBtns[bi].mask) != 0u;
                    if (AaaActionBtn(kMashBtns[bi].id, T(kMashBtns[bi].lblId, kMashBtns[bi].lblEn), pillW, 28.0f * scale, on))
                    {
                        g_app.controls.holdMashMask ^= kMashBtns[bi].mask;
                        ctrlChanged = true;
                    }
                }
            }
        }
        ImGui::EndChild();

        // Right: Keybinding Table + Quick Preset Bar
        const float rightX = wp.x + padX + leftW + 32.0f * scale;
        const float rightW = ws.x - padX * 2.0f - leftW - 32.0f * scale;
        ImGui::SetCursorScreenPos(ImVec2(rightX, wp.y + topOff));
        ImGui::BeginChild("CtrlRight", ImVec2(rightW, ws.y - topOff - 36.0f * scale), 0, 0);
        {
            DrawSectionEyebrow(T("PEMETAAN TOMBOL (KLIK UNTUK UBAH, ESC BATAL)",
                                 "KEY BINDINGS (CLICK TO REBIND, ESC TO CANCEL)"),
                               rightW);
            const float preBtnW = (rightW - 20.0f * scale) / 3.0f;
            if (AaaActionBtn("ppc", "WASD + Mouse", preBtnW, 32.0f * scale, true))
            {
                g_app.controls.ApplyPcMousePreset();
                g_app.ini.SetBool("mouse_camera", true);
                ctrlChanged = true;
                iniChanged = true;
            }
            ImGui::SameLine(0, 10.0f * scale);
            if (AaaActionBtn("pk", "Default (Z/X/C/V)", preBtnW, 32.0f * scale))
            { g_app.controls.ResetDefaults(); ctrlChanged = true; }
            ImGui::SameLine(0, 10.0f * scale);
            if (AaaActionBtn("pm", "WASD + J/K/L", preBtnW, 32.0f * scale))
            { g_app.controls.ApplyWasdPreset(); ctrlChanged = true; }
            ImGui::Dummy(ImVec2(0, 6.0f * scale));
            const ImVec2 tblSz = ImGui::GetContentRegionAvail();
            if (ImGui::BeginTable("BindTblAaa", 4,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY, tblSz))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn(T("Aksi", "Action"), ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn(T("Utama", "Primary"), ImGuiTableColumnFlags_WidthFixed, 126.0f * scale);
                ImGui::TableSetupColumn(T("Alt", "Secondary"), ImGuiTableColumnFlags_WidthFixed, 126.0f * scale);
                ImGui::TableSetupColumn("Gamepad", ImGuiTableColumnFlags_WidthFixed, 138.0f * scale);
                ImGui::TableHeadersRow();

                for (int i = 0; i < int(kControlActions.size()); ++i)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (g_fontBody) ImGui::PushFont(g_fontBody);
                    ImGui::TextUnformatted(T(kControlActions[i].labelId, kControlActions[i].labelEn));
                    if (g_fontBody) ImGui::PopFont();

                    for (int slot = 0; slot < 2; ++slot)
                    {
                        ImGui::TableNextColumn();
                        const bool cap = (g_app.rebindAction == i && g_app.rebindSlot == slot);
                        const int code = (slot == 0) ? g_app.controls.bindings[i].primary : g_app.controls.bindings[i].secondary;
                        std::string btxt = cap ? T("Tekan...", "Press...") : RaylibKeyName(code);
                        btxt += "##k_" + std::to_string(i) + "_" + std::to_string(slot);
                        if (cap)
                        {
                            ImGui::PushStyleColor(ImGuiCol_Button, Pal::Crimson);
                            ImGui::PushStyleColor(ImGuiCol_Border, Pal::Gold);
                        }
                        if (g_fontMono) ImGui::PushFont(g_fontMono);
                        if (ImGui::Button(btxt.c_str(), ImVec2(-1, 24.0f * scale)))
                        { g_app.rebindAction = i; g_app.rebindSlot = slot; g_app.rebindArmed = false; }
                        if (g_fontMono) ImGui::PopFont();
                        if (cap) ImGui::PopStyleColor(2);
                    }

                    ImGui::TableNextColumn();
                    if (g_fontMono) ImGui::PushFont(g_fontMono);
                    ImGui::TextColored(Pal::Muted, "%s", PadButtonName(g_app.controls.bindings[i].pad).c_str());
                    if (g_fontMono) ImGui::PopFont();
                }
                ImGui::EndTable();
            }
        }
        ImGui::EndChild();

        if (iniChanged) g_app.ini.Save(g_app.iniPath);
        if (ctrlChanged) g_app.controls.Save(g_app.controlsPath);
    }

    void RenderSavesOverlay(float scale, HWND hwnd)
    {
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        const float topOff = 78.0f * scale;
        const float padX = 56.0f * scale;
        const float fullW = ws.x - padX * 2.0f;

        ImGui::SetCursorScreenPos(ImVec2(wp.x + padX, wp.y + topOff));
        ImGui::BeginChild("SavesBody", ImVec2(fullW, ws.y - topOff - 36.0f * scale), 0, 0);
        {
            DrawSectionEyebrow(T("KELOLA SAVE DATA (MC0)", "SAVE DATA (MC0)"), fullW);
            ImGui::TextColored(Pal::Muted, "%s: %s", T("Folder save", "Save folder"), PathUtf8(g_app.activeSaveDir).c_str());
            ImGui::Dummy(ImVec2(0, 8.0f * scale));

            if (AaaActionBtn("bkp", T("Backup ke ZIP", "Backup to ZIP"), 190.0f * scale, 36.0f * scale))
            {
                std::string zname;
                if (g_app.BackupSavesZip(zname))
                    g_app.SetStatus(std::string("Backup: backups/") + zname);
                else
                    g_app.SetStatus(T("Backup gagal (mc0 kosong).", "Backup failed (empty mc0)."), true);
            }
            ImGui::SameLine(0, 12.0f * scale);
            if (AaaActionBtn("rst", T("Pulihkan ZIP...", "Restore ZIP..."), 190.0f * scale, 36.0f * scale))
            {
                if (g_app.RestoreSavesZip(hwnd)) g_app.SetStatus(T("Save dipulihkan.", "Saves restored."));
            }
            ImGui::SameLine(0, 12.0f * scale);
            if (AaaActionBtn("imp", T("Impor Memory Card (.ps2)...", "Import Memory Card (.ps2)..."), 235.0f * scale, 36.0f * scale, true))
                g_app.ImportPcsx2Card(hwnd);
            ImGui::SameLine(0, 12.0f * scale);
            if (AaaActionBtn("ref", IC_REFRESH, 38.0f * scale, 36.0f * scale))
                g_app.RefreshSaves();

            ImGui::Dummy(ImVec2(0, 18.0f * scale));
            DrawSectionEyebrow(T("DAFTAR FILE SAVE", "SAVE FILES"), fullW);
            if (g_app.saveFiles.empty())
            {
                ImGui::TextColored(Pal::Muted, "%s",
                                   T("Belum ada file save di mc0/. Mulai game atau impor file .ps2 dari PCSX2.",
                                     "No save files in mc0/. Start the game or import a .ps2 card from PCSX2."));
            }
            else if (ImGui::BeginTable("SaveTblAaa", 3,
                                       ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY,
                                       ImGui::GetContentRegionAvail()))
            {
                ImGui::TableSetupColumn(T("File", "File"), ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn(T("Ukuran", "Size"), ImGuiTableColumnFlags_WidthFixed, 130.0f * scale);
                ImGui::TableSetupColumn(T("Diubah", "Modified"), ImGuiTableColumnFlags_WidthFixed, 190.0f * scale);
                ImGui::TableHeadersRow();
                for (const auto &r : g_app.saveFiles)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(r.name.c_str());
                    ImGui::TableNextColumn(); ImGui::Text("%.1f KB", r.sizeBytes / 1024.0);
                    ImGui::TableNextColumn(); ImGui::TextColored(Pal::Muted, "%s", r.modified.c_str());
                }
                ImGui::EndTable();
            }
        }
        ImGui::EndChild();
    }

    void RenderToolsOverlay(float scale)
    {
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        const float topOff = 78.0f * scale;
        const float padX = 56.0f * scale;
        const float fullW = ws.x - padX * 2.0f;

        ImGui::SetCursorScreenPos(ImVec2(wp.x + padX, wp.y + topOff));
        ImGui::BeginChild("ToolsBody", ImVec2(fullW, ws.y - topOff - 36.0f * scale), 0, 0);
        {
            DrawSectionEyebrow(T("FILE GAME & SISTEM", "GAME FILES & SYSTEM"), fullW);
            if (g_fontMono) ImGui::PushFont(g_fontMono);
            ImGui::TextColored(Pal::Muted, "Runner : %s", PathUtf8(g_app.runnerExe).c_str());
            ImGui::TextColored(Pal::Muted, "Game   : %s", PathUtf8(g_app.elfPath).c_str());
            if (IsIsoFilePath(g_app.elfPath))
                ImGui::TextColored(Pal::Green, "%s", T("Mode   : Direct ISO9660 Stream (tanpa ekstrak)", "Mode   : Direct ISO9660 Stream (no extraction needed)"));
            else if (g_app.shaMatch)
                ImGui::TextColored(Pal::Green, "SHA-256: OK (%s...)", g_app.elfSha256.substr(0, 24).c_str());
            else
                ImGui::TextColored(Pal::Red, "%s", T("SHA-256: Tidak cocok / file belum dipilih", "SHA-256: Mismatch / file missing"));
            if (g_fontMono) ImGui::PopFont();

            ImGui::Dummy(ImVec2(0, 8.0f * scale));
            if (AaaToggleRow("dbgcon", T("Tampilkan Jendela Console Saat Game Jalan", "Show Console Window While Running"),
                             nullptr, &g_app.showDebugConsole, fullW))
                g_app.SavePrefs();

            ImGui::Dummy(ImVec2(0, 10.0f * scale));
            if (AaaActionBtn("olog", T("Buka Folder Log", "Open Log Folder"), 155.0f * scale, 34.0f * scale))
            {
                std::error_code ec;
                const fs::path logsDir = (g_app.dataRoot.empty() ? g_app.root : g_app.dataRoot) / "04_LOGS";
                fs::create_directories(logsDir, ec);
                ShellExecuteW(nullptr, L"open", logsDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            ImGui::SameLine(0, 8.0f * scale);
            if (AaaActionBtn("eiso", T("Ekstrak ISO PS2...", "Extract PS2 ISO..."), 155.0f * scale, 34.0f * scale, g_app.elfPath.empty()))
                g_app.ExtractPs2Iso(GetActiveWindow());
            ImGui::SameLine(0, 8.0f * scale);
            if (AaaActionBtn("brun", T("Pilih Runner...", "Select Runner..."), 140.0f * scale, 34.0f * scale))
            {
                if (g_app.BrowseCustomFile(GetActiveWindow(), L"Runner Executable (*.exe)\0*.exe\0All Files (*.*)\0*.*\0", g_app.customRunnerExe))
                { g_app.runnerExe = FindRunnerExe(g_app.root, g_app.customRunnerExe); g_app.SavePrefs(); }
            }
            ImGui::SameLine(0, 8.0f * scale);
            if (AaaActionBtn("belf", T("Pilih ELF / ISO...", "Select ELF / ISO..."), 150.0f * scale, 34.0f * scale))
            {
                if (g_app.BrowseCustomFile(GetActiveWindow(), L"PS2 Game (SLPM_668.48; *.iso)\0SLPM_668.48;*.elf;*.iso\0All Files (*.*)\0*.*\0", g_app.customElfPath))
                { g_app.elfPath = FindElfPath(g_app.root, g_app.customElfPath); g_app.RefreshSaves(); g_app.RefreshElfSha(); g_app.SavePrefs(); }
            }
            ImGui::SameLine(0, 8.0f * scale);
            if (AaaActionBtn("rsha", T("Cek SHA-256", "Verify SHA-256"), 135.0f * scale, 34.0f * scale))
                g_app.RefreshElfSha();
            ImGui::SameLine(0, 8.0f * scale);
            if (AaaActionBtn("rlog", T("Muat Ulang Log", "Reload Log"), 135.0f * scale, 34.0f * scale))
                g_app.RefreshRuntimeLog();

            ImGui::Dummy(ImVec2(0, 16.0f * scale));
            DrawSectionEyebrow(T("LOG TERAKHIR (04_LOGS/last_run.log)", "RECENT LOG (04_LOGS/last_run.log)"), fullW);
            ImGui::BeginChild("LogScrollAaa", ImGui::GetContentRegionAvail(), 0, ImGuiWindowFlags_HorizontalScrollbar);
            if (g_fontMono) ImGui::PushFont(g_fontMono);
            ImGui::TextColored(Pal::Muted, "%s",
                               g_app.runtimeLogTail.empty() ? T("(Belum ada log runtime)", "(No runtime log yet)") : g_app.runtimeLogTail.c_str());
            if (g_fontMono) ImGui::PopFont();
            ImGui::EndChild();
        }
        ImGui::EndChild();
    }

    // Track whether cursor sits on a nav chrome interactive control so dragbar moves window cleanly everywhere else
    bool g_topBarHoveredInteractive = false;

    void RenderFrameUi(float scale, HWND hwnd, float dt)
    {
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("##AaaRoot", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

        RenderBackdrop(scale, g_app.activeTab != 0, dt);
        RenderTopNavChrome(scale, hwnd, g_topBarHoveredInteractive);

        switch (g_app.activeTab)
        {
        case 0: RenderHeroStage(scale); break;
        case 1: RenderSettingsOverlay(scale); break;
        case 2: RenderControlsOverlay(scale); break;
        case 3: RenderSavesOverlay(scale, hwnd); break;
        case 4: RenderToolsOverlay(scale); break;
        default: break;
        }

        if (g_app.crashPopupPending)
        {
            ImGui::OpenPopup("##CrashDiagModal");
            g_app.crashPopupPending = false;
        }
        if (ImGui::BeginPopupModal("##CrashDiagModal", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
        {
            DrawSectionEyebrow(T("GAME BERHENTI TIDAK WAJAR", "CRASH REPORT"), 420.0f * scale);
            ImGui::TextColored(Pal::Red, "Exit Code: 0x%08lX", static_cast<unsigned long>(g_app.lastCrashExitCode));
            if (!g_app.lastCrashZipName.empty())
                ImGui::TextColored(Pal::Ivory, "File log: 04_LOGS/%s", g_app.lastCrashZipName.c_str());
            ImGui::Dummy(ImVec2(0, 10.0f * scale));
            if (AaaActionBtn("copen", T("Buka Folder Log", "Open Log Folder"), 190.0f * scale, 34.0f * scale, true))
            {
                std::error_code ec;
                const fs::path logsDir = (g_app.dataRoot.empty() ? g_app.root : g_app.dataRoot) / "04_LOGS";
                fs::create_directories(logsDir, ec);
                ShellExecuteW(nullptr, L"open", logsDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine(0, 12.0f * scale);
            if (AaaActionBtn("ccls", T("Tutup", "Close"), 120.0f * scale, 34.0f * scale))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }

        ImGui::End();
    }

    // =========================================================================
    // Win32 Frameless WndProc & Font Loader
    // =========================================================================

    LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
            return true;

        switch (msg)
        {
        case WM_NCCALCSIZE:
            if (wParam == TRUE)
                return 0; // Seamless borderless client area keeping resize/Aero snap intact
            break;
        case WM_NCHITTEST:
        {
            RECT rc{};
            GetWindowRect(hWnd, &rc);
            const int x = GET_X_LPARAM(lParam);
            const int y = GET_Y_LPARAM(lParam);
            const int bw = int(6.0f * g_dpiScale);
            if (!IsZoomed(hWnd))
            {
                const bool L = x < rc.left + bw, R = x >= rc.right - bw;
                const bool T = y < rc.top + bw, B = y >= rc.bottom - bw;
                if (T && L) return HTTOPLEFT;
                if (T && R) return HTTOPRIGHT;
                if (B && L) return HTBOTTOMLEFT;
                if (B && R) return HTBOTTOMRIGHT;
                if (L) return HTLEFT;
                if (R) return HTRIGHT;
                if (T) return HTTOP;
                if (B) return HTBOTTOM;
            }
            if (y < rc.top + int(58.0f * g_dpiScale) && !g_topBarHoveredInteractive)
                return HTCAPTION;
            return HTCLIENT;
        }
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED)
            {
                g_resizeWidth = LOWORD(lParam);
                g_resizeHeight = HIWORD(lParam);
            }
            return 0;
        case WM_GETMINMAXINFO:
        {
            auto *mmi = reinterpret_cast<MINMAXINFO *>(lParam);
            mmi->ptMinTrackSize.x = int(1020 * g_dpiScale);
            mmi->ptMinTrackSize.y = int(640 * g_dpiScale);
            return 0;
        }
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    void LoadFonts(float scale)
    {
        ImGuiIO &io = ImGui::GetIO();
        io.Fonts->Clear();

        static const ImWchar kIconRanges[] = {0xE700, 0xF8FF, 0};
        const fs::path fdir = GetSystemFontsDir();
        const fs::path icPath = fs::exists(fdir / "SegoeIcons.ttf") ? (fdir / "SegoeIcons.ttf") : (fdir / "segmdl2.ttf");
        const bool hasIcon = fs::exists(icPath);

        auto load = [&](std::initializer_list<const wchar_t *> cands, float px, bool mergeIcons) -> ImFont *
        {
            ImFont *f = nullptr;
            for (const wchar_t *nm : cands)
            {
                if (fs::exists(fdir / nm))
                {
                    f = io.Fonts->AddFontFromFileTTF(PathUtf8(fdir / nm).c_str(), px);
                    break;
                }
            }
            if (!f) f = io.Fonts->AddFontDefault();
            if (mergeIcons && hasIcon)
            {
                ImFontConfig cfg{};
                cfg.MergeMode = true;
                cfg.PixelSnapH = true;
                cfg.GlyphMinAdvanceX = px;
                io.Fonts->AddFontFromFileTTF(PathUtf8(icPath).c_str(), px, &cfg, kIconRanges);
            }
            return f;
        };

        g_fontBody = load({L"segoeui.ttf"}, 16.5f * scale, true);
        g_fontSemi = load({L"segoeuib.ttf", L"segoeui.ttf"}, 15.0f * scale, true);
        g_fontSmall = load({L"segoeui.ttf"}, 13.5f * scale, true);
        g_fontEyebrow = load({L"segoeuib.ttf", L"segoeui.ttf"}, 12.0f * scale, true);
        g_fontHeroBig = load({L"bahnschrift.ttf", L"segoeuib.ttf"}, 54.0f * scale, false);
        g_fontHeroSub = load({L"bahnschrift.ttf", L"segoeui.ttf"}, 20.0f * scale, false);
        g_fontCta = load({L"bahnschrift.ttf", L"segoeuib.ttf"}, 18.5f * scale, true);
        g_fontMono = load({L"CascadiaMono.ttf", L"consola.ttf"}, 13.0f * scale, false);
    }

    int RunSelfTest()
    {
        g_app.Init();
        const fs::path logRoot = g_app.dataRoot.empty() ? g_app.root : g_app.dataRoot;
        const fs::path tmpIni = logRoot / "04_LOGS" / "_tmp_native_selftest.ini";
        const fs::path tmpCtrl = logRoot / "04_LOGS" / "_tmp_native_ctrl.ini";
        const fs::path outReport = logRoot / "04_LOGS" / "launcher_selftest.txt";

        BasaraIni defIni;
        defIni.ResetDefaults();
        const bool defLangOk = (defIni.Get("subtitle_lang") == "id" &&
                                defIni.Get("ui_language") == "id" &&
                                defIni.Get("text_language") == "id");

        BasaraIni ti;
        ti.ResetDefaults();
        ti.Set("aspect", "21:9");
        ti.SetFloat("upscale", 6.0f, 1);
        ti.SetInt("post_preset", 2);
        ti.SetInt("present_filter", 2);
        ti.SetInt("sprite_upscale", 1);
        ti.SetBool("mipmaps_3d", true);
        ti.SetInt("ssao", 2);
        ti.SetBool("hdr_bloom", true);
        ti.SetInt("tonemap", 1);
        ti.SetInt("draw_distance", 2);
        ti.SetBool("disable_motion_blur", true);
        ti.Set("subtitle_lang", "id");
        ti.Set("ui_language", "en");
        ti.Set("text_language", "id");
        ti.SetBool("log_untranslated_strings", true);
        ti.SetInt("camera_fov", 115);
        ti.SetInt("rumble_strength", 75);
        ti.SetBool("fmv_blur_sidebars", false);
        ti.SetBool("fast_forward", true);
        ti.SetInt("fast_forward_speed", 3);
        ti.SetInt("depth_fog", 2);
        ti.SetInt("rim_light", 1);
        ti.SetBool("water_contact_fx", true);
        ti.SetBool("vfx_bloom_boost", true);
        ti.SetBool("fix_z_fighting", true);
        ti.SetBool("frame_pacing", false);
        const bool iniOk = ti.Save(tmpIni);
        BasaraIni li;
        li.Load(tmpIni);
        const bool iniMatch = defLangOk && iniOk && li.Get("aspect") == "21:9" && std::abs(li.Float("upscale", 0.0f) - 6.0f) < 0.1f &&
                              li.Int("post_preset") == 2 && li.Int("present_filter") == 2 && li.Int("sprite_upscale") == 1 &&
                              li.Flag("mipmaps_3d", false) && li.Int("ssao") == 2 && li.Flag("hdr_bloom", false) &&
                              li.Int("tonemap") == 1 && li.Int("draw_distance") == 2 && li.Flag("disable_motion_blur", false) &&
                              li.Get("subtitle_lang") == "id" && li.Get("ui_language") == "en" &&
                              li.Get("text_language") == "id" && li.Flag("log_untranslated_strings", false) &&
                              li.Int("camera_fov") == 115 && li.Int("rumble_strength") == 75 &&
                              !li.Flag("fmv_blur_sidebars", true) && li.Flag("fast_forward", false) &&
                              li.Int("fast_forward_speed") == 3 && li.Int("depth_fog") == 2 &&
                              li.Int("rim_light") == 1 && li.Flag("water_contact_fx", false) &&
                              li.Flag("vfx_bloom_boost", false) && li.Flag("fix_z_fighting", false) &&
                              !li.Flag("frame_pacing", true);

        ControlsIni tc;
        tc.ResetDefaults();
        tc.ApplyPcMousePreset();
        tc.holdMashEnabled = true;
        tc.holdMashMask = 0x8000u;
        const bool ctrlOk = tc.Save(tmpCtrl);
        ControlsIni lc;
        lc.Load(tmpCtrl);
        const bool ctrlMatch = ctrlOk && lc.bindings[6].primary == -1 && lc.bindings[7].primary == -2 &&
                               lc.holdMashEnabled && lc.holdMashMask == 0x8000u &&
                               PsEscapeSingle("D'Arcy") == "D''Arcy";

        std::error_code ec;
        fs::remove(tmpIni, ec);
        fs::remove(tmpCtrl, ec);

        const bool heroOk = (FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PNG_HERO), RT_RCDATA) != nullptr) ||
                            fs::is_regular_file(g_app.root / "07_SCRIPTS" / "launcher_assets" / "hero_backdrop.png");
        const bool iconOk = (FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PNG_ICON0), RT_RCDATA) != nullptr);
        const bool winIconOk = LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDR_ICON_APP), IMAGE_ICON, 48, 48, LR_DEFAULTCOLOR) != nullptr;
        const wchar_t *ciEnv = _wgetenv(L"GITHUB_ACTIONS");
        const bool isCiNoDump = (ciEnv && wcscmp(ciEnv, L"true") == 0 && g_app.elfPath.empty());
        const bool isPortableNoDump = (!g_app.runnerExe.empty() && g_app.elfPath.empty() &&
                                       fs::is_regular_file(g_app.root / "bin" / "ps2EntryRunner.exe"));
        const bool runtimeReady = isCiNoDump ? true : (isPortableNoDump ? true : (!g_app.runnerExe.empty() && g_app.shaMatch));
        const bool allPass = iniMatch && ctrlMatch && heroOk && iconOk && winIconOk && runtimeReady;

        std::ostringstream rep;
        rep << "STATUS=" << (allPass ? "PASS" : "FAIL") << "\n"
            << "ini_roundtrip=" << (iniMatch ? 1 : 0) << "\n"
            << "controls_roundtrip=" << (ctrlMatch ? 1 : 0) << "\n"
            << "hero_backdrop_asset=" << (heroOk ? 1 : 0) << "\n"
            << "icon0_asset=" << (iconOk ? 1 : 0) << "\n"
            << "win32_icon_res=" << (winIconOk ? 1 : 0) << "\n"
            << "elf_sha256_match=" << (isCiNoDump ? "SKIP_CI" : (isPortableNoDump ? "SKIP_NO_DUMP" : (g_app.shaMatch ? "1" : "0"))) << "\n";
        WriteTextAtomic(outReport, rep.str());
        return allPass ? 0 : 1;
    }
} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool doSelfTest = false;
    fs::path dumpScreenshotsDir;
    for (int i = 1; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--selftest") == 0) doSelfTest = true;
        else if (wcscmp(argv[i], L"--dump-screenshots") == 0 && i + 1 < argc) dumpScreenshotsDir = argv[++i];
    }
    if (argv) LocalFree(argv);

    if (doSelfTest)
    {
        const int rc = RunSelfTest();
        CoUninitialize();
        return rc;
    }

    if (HMODULE shell32 = GetModuleHandleW(L"shell32.dll"))
    {
        using SetAppIdFn = HRESULT(WINAPI *)(PCWSTR);
        if (auto fn = reinterpret_cast<SetAppIdFn>(GetProcAddress(shell32, "SetCurrentProcessExplicitAppUserModelID")))
            fn(kAppUserModelId);
    }

    ImGui_ImplWin32_EnableDpiAwareness();
    g_app.Init();
    InitEmbers();

    const int bigW = GetSystemMetrics(SM_CXICON), bigH = GetSystemMetrics(SM_CYICON);
    const int smW = GetSystemMetrics(SM_CXSMICON), smH = GetSystemMetrics(SM_CYSMICON);
    HICON hBig = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(IDR_ICON_APP), IMAGE_ICON, bigW, bigH, LR_DEFAULTCOLOR));
    HICON hSmall = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(IDR_ICON_APP), IMAGE_ICON, smW, smH, LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{sizeof(WNDCLASSEXW), CS_CLASSDC, WndProc, 0L, 0L, hInstance,
                   hBig, LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, kWindowClass, hSmall};
    RegisterClassExW(&wc);

    const bool dumpMode = !dumpScreenshotsDir.empty();
    g_dpiScale = 1.0f;
    if (!dumpMode)
    {
        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        g_dpiScale = std::clamp(ImGui_ImplWin32_GetDpiScaleForMonitor(mon), 1.0f, 2.0f);
    }

    const int initW = int(std::round(1240.0f * g_dpiScale));
    const int initH = int(std::round(720.0f * g_dpiScale));

    HWND hwnd = CreateWindowExW(
        0, kWindowClass, kWindowTitle, WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, initW, initH,
        nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) { CoUninitialize(); return 1; }

    // Center nicely on work area
    if (!dumpMode)
    {
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        const int cx = wa.left + ((wa.right - wa.left) - initW) / 2;
        const int cy = wa.top + ((wa.bottom - wa.top) - initH) / 2;
        SetWindowPos(hwnd, nullptr, cx, cy, initW, initH, SWP_NOZORDER | SWP_FRAMECHANGED);
    }

    if (hBig) SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hBig));
    if (hSmall) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hSmall));

    // Windows 11 rounded corners + dark mode shadow
    const DWORD cornerPref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &cornerPref, sizeof(cornerPref));
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

    if (!CreateDeviceD3D(hwnd))
    {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        UnregisterClassW(kWindowClass, hInstance);
        CoUninitialize();
        return 1;
    }

    if (!dumpMode)
    {
        ShowWindow(hwnd, SW_SHOWDEFAULT);
        UpdateWindow(hwnd);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ApplyTheme(g_dpiScale);
    LoadFonts(g_dpiScale);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    const fs::path assetDir = g_app.root / "07_SCRIPTS" / "launcher_assets";
    LoadTextureAsset(IDR_PNG_HERO, assetDir / "hero_backdrop.png", g_texHero);
    LoadTextureAsset(IDR_PNG_COVER, assetDir / "cover_basara2.png", g_texCover);
    LoadTextureAsset(IDR_PNG_ICON0, assetDir / "icon0.png", g_texIcon);

    if (dumpMode)
    {
        struct ShotSpec { int tab; int cat; const char *filename; };
        const ShotSpec shots[7] = {
            {0, 0, "tab_play.png"},
            {1, 0, "tab_settings.png"},
            {1, 1, "tab_settings_visual.png"},
            {1, 3, "tab_settings_mods.png"},
            {2, 0, "tab_controls.png"},
            {3, 0, "tab_saves.png"},
            {4, 0, "tab_tools.png"},
        };
        g_pSwapChain->ResizeBuffers(0, UINT(initW), UINT(initH), DXGI_FORMAT_UNKNOWN, 0);
        CleanupRenderTarget();
        CreateRenderTarget();

        for (const auto &sh : shots)
        {
            g_app.activeTab = sh.tab;
            g_app.settingsCat = sh.cat;
            for (int f = 0; f < 3; ++f)
            {
                ImGui_ImplDX11_NewFrame();
                ImGui_ImplWin32_NewFrame();
                io.DisplaySize = ImVec2(float(initW), float(initH));
                ImGui::NewFrame();
                RenderFrameUi(g_dpiScale, hwnd, 0.016f);
                ImGui::Render();

                const float clearCol[4] = {Pal::Obsidian.x, Pal::Obsidian.y, Pal::Obsidian.z, 1.0f};
                g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
                g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clearCol);
                ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            }
            g_pd3dDeviceContext->Flush();
            SaveBackbufferPng(dumpScreenshotsDir / sh.filename);
        }
    }
    else
    {
        bool done = false;
        while (!done)
        {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                if (msg.message == WM_QUIT) done = true;
            }
            if (done) break;

            if (g_resizeWidth != 0 && g_resizeHeight != 0)
            {
                CleanupRenderTarget();
                g_pSwapChain->ResizeBuffers(0, g_resizeWidth, g_resizeHeight, DXGI_FORMAT_UNKNOWN, 0);
                g_resizeWidth = 0;
                g_resizeHeight = 0;
                CreateRenderTarget();
            }

            g_app.PollGamepads(ImGui::GetTime());

            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();

            RenderFrameUi(g_dpiScale, hwnd, std::clamp(io.DeltaTime, 0.0f, 0.05f));

            ImGui::Render();
            const float clearCol[4] = {Pal::Obsidian.x, Pal::Obsidian.y, Pal::Obsidian.z, 1.0f};
            g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
            g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clearCol);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            g_pSwapChain->Present(1, 0);
        }
    }

    g_texHero.Release();
    g_texCover.Release();
    g_texIcon.Release();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(kWindowClass, hInstance);
    CoUninitialize();
    return 0;
}
