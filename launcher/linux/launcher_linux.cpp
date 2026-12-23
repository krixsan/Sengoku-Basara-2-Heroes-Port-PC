#include "raylib.h"
#include "imgui.h"
#include "rlImGui.h"

#include <GL/gl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    struct IniKeyDefault
    {
        const char *key;
        const char *val;
    };

    // 1:1 schema with Windows launcher.cpp (Linux-safe defaults for portable dist)
    constexpr std::array<IniKeyDefault, 66> kDefaultIni = {{
        {"aspect", "16:9"},
        {"true_widescreen_3d", "1"},
        {"keep_hud_43", "1"},
        {"half_pixel_bloom", "0"},
        {"cas_sharpen", "0.25"},
        {"anisotropy", "4"},
        {"fxaa", "0"},
        {"shade_boost", "0"},
        {"brightness", "50"},
        {"contrast", "50"},
        {"saturation", "50"},
        {"gamma", "50"},
        {"pause_on_menu", "1"},
        {"upscale", "1"},
        {"vsync", "1"},
        {"fullscreen", "0"},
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
        {"subtitle_lang", "off"},
        {"log_audio_clips", "0"},
        {"post_preset", "0"},
        {"discord_rpc", "0"},
        {"present_filter", "0"},
        {"sprite_upscale", "0"},
        {"mipmaps_3d", "1"},
        {"ssao", "0"},
        {"hdr_bloom", "0"},
        {"tonemap", "0"},
        {"draw_distance", "0"},
        {"disable_motion_blur", "0"},
        {"ui_language", "en"},
        {"text_language", "en"},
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

    std::string Trim(const std::string &s)
    {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
    }

    std::string ToLower(std::string s)
    {
        for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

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

        bool Load(const fs::path &p)
        {
            ResetDefaults();
            std::ifstream in(p);
            if (!in.is_open()) return false;
            std::string line;
            while (std::getline(in, line))
            {
                std::string t = Trim(line);
                if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') continue;
                size_t eq = t.find('=');
                if (eq == std::string::npos) continue;
                std::string k = Trim(t.substr(0, eq));
                std::string v = Trim(t.substr(eq + 1));
                if (k.empty()) continue;
                if (kv.find(k) == kv.end())
                    extraOrder.push_back(k);
                kv[k] = v;
            }
            return true;
        }

        bool Save(const fs::path &p) const
        {
            std::ofstream out(p, std::ios::trunc);
            if (!out.is_open()) return false;
            out << "[Settings]\n";
            for (const auto &d : kDefaultIni)
            {
                auto it = kv.find(d.key);
                out << d.key << "=" << (it != kv.end() ? it->second : d.val) << "\n";
            }
            for (const auto &k : extraOrder)
            {
                auto it = kv.find(k);
                if (it != kv.end())
                    out << k << "=" << it->second << "\n";
            }
            return out.good();
        }

        std::string Get(const std::string &k, const std::string &def = "") const
        {
            auto it = kv.find(k);
            return it != kv.end() ? it->second : def;
        }

        int GetInt(const std::string &k, int def = 0) const
        {
            auto it = kv.find(k);
            if (it == kv.end()) return def;
            try { return std::stoi(it->second); } catch (...) { return def; }
        }

        float GetFloat(const std::string &k, float def = 0.0f) const
        {
            auto it = kv.find(k);
            if (it == kv.end()) return def;
            try { return std::stof(it->second); } catch (...) { return def; }
        }

        bool GetBool(const std::string &k, bool def = false) const
        {
            std::string v = ToLower(Get(k, def ? "1" : "0"));
            return (v == "1" || v == "true" || v == "yes" || v == "on");
        }

        void Set(const std::string &k, const std::string &v)
        {
            if (kv.find(k) == kv.end())
            {
                bool isKnown = false;
                for (const auto &d : kDefaultIni)
                    if (k == d.key) { isKnown = true; break; }
                if (!isKnown && std::find(extraOrder.begin(), extraOrder.end(), k) == extraOrder.end())
                    extraOrder.push_back(k);
            }
            kv[k] = v;
        }

        void SetInt(const std::string &k, int v) { Set(k, std::to_string(v)); }
        void SetBool(const std::string &k, bool v) { Set(k, v ? "1" : "0"); }
        void SetFloat(const std::string &k, float v)
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.2f", v);
            Set(k, buf);
        }
    };

    fs::path GetSelfExeDir()
    {
        char buf[4096]{};
        ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0)
        {
            buf[n] = '\0';
            return fs::path(buf).parent_path();
        }
        return fs::current_path();
    }

    fs::path DetectRootDir()
    {
        fs::path exeDir = GetSelfExeDir();
        if (fs::exists(exeDir / "bin" / "ps2EntryRunner") ||
            fs::exists(exeDir / "basara2.ini") ||
            fs::exists(exeDir / "translations"))
            return exeDir;
        fs::path cur = exeDir;
        for (int i = 0; i < 4; ++i)
        {
            if (fs::exists(cur / "bin" / "ps2EntryRunner") || fs::exists(cur / "00_GAME_DUMP"))
                return cur;
            if (!cur.has_parent_path() || cur.parent_path() == cur) break;
            cur = cur.parent_path();
        }
        return exeDir;
    }

    bool CommandExists(const char *cmd)
    {
        std::string check = std::string("command -v ") + cmd + " >/dev/null 2>&1";
        return std::system(check.c_str()) == 0;
    }

    std::string RunCaptureStdout(const std::string &cmd)
    {
        std::string out;
        FILE *fp = popen(cmd.c_str(), "r");
        if (!fp) return out;
        char buf[512];
        while (std::fgets(buf, sizeof(buf), fp))
            out += buf;
        pclose(fp);
        return Trim(out);
    }

    void OpenFolderXdg(const fs::path &dir)
    {
        std::error_code ec;
        fs::create_directories(dir, ec);
        pid_t pid = fork();
        if (pid == 0)
        {
            const char *argv[] = {"xdg-open", dir.c_str(), nullptr};
            execvp("xdg-open", const_cast<char *const *>(argv));
            _exit(127);
        }
    }

    void OpenUrlXdg(const char *url)
    {
        pid_t pid = fork();
        if (pid == 0)
        {
            const char *argv[] = {"xdg-open", url, nullptr};
            execvp("xdg-open", const_cast<char *const *>(argv));
            _exit(127);
        }
    }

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
        {"ls_up", "Analog Kiri Atas", "Left Stick Up", 0u, false},
        {"ls_down", "Analog Kiri Bawah", "Left Stick Down", 0u, false},
        {"ls_left", "Analog Kiri Kiri", "Left Stick Left", 0u, false},
        {"ls_right", "Analog Kiri Kanan", "Left Stick Right", 0u, false},
        {"rs_up", "Analog Kanan Atas", "Right Stick Up", 0u, false},
        {"rs_down", "Analog Kanan Bawah", "Right Stick Down", 0u, false},
        {"rs_left", "Analog Kanan Kiri", "Right Stick Left", 0u, false},
        {"rs_right", "Analog Kanan Kanan", "Right Stick Right", 0u, false},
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

        bool Load(const fs::path &path)
        {
            ResetDefaults();
            std::ifstream in(path);
            if (!in.is_open()) return false;
            std::string line;
            while (std::getline(in, line))
            {
                size_t hash = line.find_first_of("#;");
                if (hash != std::string::npos) line = line.substr(0, hash);
                std::string t = Trim(line);
                if (t.empty() || t[0] == '[') continue;
                size_t eq = t.find('=');
                if (eq == std::string::npos) continue;
                std::string k = ToLower(Trim(t.substr(0, eq)));
                std::string v = Trim(t.substr(eq + 1));
                if (k == "hold_mash_enabled")
                {
                    std::string lv = ToLower(v);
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
            return true;
        }

        bool Save(const fs::path &path) const
        {
            std::ofstream out(path, std::ios::trunc);
            if (!out.is_open()) return false;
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
            return out.good();
        }
    };

    std::string KeyNameShort(int k)
    {
        if (k == 0) return "None";
        if (k == -1) return "Mouse1";
        if (k == -2) return "Mouse2";
        if (k == -3) return "Mouse3";
        if (k == -4) return "Mouse4";
        if (k == -5) return "Mouse5";
        if (k == 32) return "Space";
        if (k == 256) return "Esc";
        if (k == 257) return "Enter";
        if (k == 258) return "Tab";
        if (k == 262) return "Right";
        if (k == 263) return "Left";
        if (k == 264) return "Down";
        if (k == 265) return "Up";
        if (k == 340) return "LShift";
        if (k == 344) return "RShift";
        if (k >= 'A' && k <= 'Z') return std::string(1, static_cast<char>(k));
        if (k >= '0' && k <= '9') return std::string(1, static_cast<char>(k));
        return "Key#" + std::to_string(k);
    }

    double ReadSystemRamGb()
    {
        std::ifstream in("/proc/meminfo");
        std::string k;
        uint64_t kb = 0;
        std::string unit;
        while (in >> k >> kb >> unit)
        {
            if (k == "MemTotal:")
                return static_cast<double>(kb) / (1024.0 * 1024.0);
        }
        return 8.0;
    }

    struct GpuProfile
    {
        std::string renderer = "Unknown GPU";
        std::string vendor = "Unknown";
        bool isIntegratedOrSw = true;
        bool isSoftware = false;
        double ramGb = 8.0;
        unsigned cpuCores = 4;
    };

    GpuProfile ClassifyGpu(const std::string &renderer, const std::string &vendor, double ramGb, unsigned cores)
    {
        GpuProfile p;
        p.renderer = renderer.empty() ? "Unknown GPU" : renderer;
        p.vendor = vendor.empty() ? "Unknown" : vendor;
        p.ramGb = ramGb;
        p.cpuCores = cores > 0 ? cores : 4;
        std::string low = ToLower(p.renderer + " " + p.vendor);
        p.isSoftware = (low.find("llvmpipe") != std::string::npos ||
                        low.find("softpipe") != std::string::npos ||
                        low.find("swrast") != std::string::npos);
        bool isDiscrete = (low.find("rtx") != std::string::npos ||
                           low.find("gtx") != std::string::npos ||
                           low.find("radeon rx") != std::string::npos ||
                           low.find("arc a") != std::string::npos ||
                           low.find("quadro") != std::string::npos);
        bool isApu = (low.find("vangogh") != std::string::npos ||
                      low.find("steam deck") != std::string::npos ||
                      low.find("intel") != std::string::npos ||
                      low.find("radeon graphics") != std::string::npos ||
                      low.find("vega") != std::string::npos);
        p.isIntegratedOrSw = p.isSoftware || (isApu && !isDiscrete) || !isDiscrete;
        return p;
    }

    struct LauncherApp
    {
        fs::path root;
        fs::path runnerExe;
        fs::path iniPath;
        fs::path controlsPath;
        fs::path statePath;
        BasaraIni ini;
        ControlsIni controls;
        GpuProfile gpu;

        char gamePathBuf[1024]{};
        bool gamePathValid = false;
        bool gameIsIso = false;
        bool hasZenity = false;
        bool hasKdialog = false;

        pid_t childPid = -1;
        std::string statusMsg;
        bool statusError = false;

        bool IsIndonesian() const
        {
            return ToLower(ini.Get("ui_language", "en")) == "id";
        }

        const char *T(const char *idText, const char *enText) const
        {
            return IsIndonesian() ? idText : enText;
        }

        void SetStatus(const std::string &msg, bool err = false)
        {
            statusMsg = msg;
            statusError = err;
        }

        void LoadState()
        {
            std::ifstream in(statePath);
            std::string line;
            while (std::getline(in, line))
            {
                std::string t = Trim(line);
                if (t.rfind("last_game_path=", 0) == 0)
                {
                    std::string p = Trim(t.substr(15));
                    std::snprintf(gamePathBuf, sizeof(gamePathBuf), "%s", p.c_str());
                }
            }
            if (gamePathBuf[0] == '\0')
            {
                const fs::path cands[] = {
                    root / "game" / "SLPM_668.48",
                    root / "SLPM_668.48",
                    root.parent_path() / "SLPM_668.48",
                    root / "00_GAME_DUMP" / "extracted" / "SLPM_668.48",
                };
                std::error_code ec;
                for (const auto &c : cands)
                {
                    if (fs::is_regular_file(c, ec))
                    {
                        std::snprintf(gamePathBuf, sizeof(gamePathBuf), "%s", c.c_str());
                        break;
                    }
                }
            }
            ValidateGamePath();
        }

        void SaveState() const
        {
            std::ofstream out(statePath, std::ios::trunc);
            if (out.is_open())
                out << "last_game_path=" << gamePathBuf << "\n";
        }

        void ValidateGamePath()
        {
            std::error_code ec;
            fs::path p(Trim(gamePathBuf));
            gamePathValid = !p.empty() && fs::is_regular_file(p, ec);
            gameIsIso = false;
            if (gamePathValid)
            {
                std::string ext = ToLower(p.extension().string());
                gameIsIso = (ext == ".iso");
            }
        }

        void InitPaths()
        {
            root = DetectRootDir();
            iniPath = root / "basara2.ini";
            controlsPath = root / "controls.ini";
            statePath = root / "launcher_state.ini";
            const fs::path runnerCands[] = {
                root / "bin" / "ps2EntryRunner",
                root / "ps2EntryRunner",
            };
            std::error_code ec;
            for (const auto &c : runnerCands)
            {
                if (fs::is_regular_file(c, ec))
                {
                    runnerExe = c;
                    break;
                }
            }
            ini.Load(iniPath);
            controls.Load(controlsPath);
            hasZenity = CommandExists("zenity");
            hasKdialog = CommandExists("kdialog");
            LoadState();
        }

        int CurrentPresetIdx() const
        {
            int up = ini.GetInt("upscale", 1);
            int ssao = ini.GetInt("ssao", 0);
            bool bloom = ini.GetBool("hdr_bloom", false);
            if (up == 1 && ssao == 0 && !bloom) return 0;
            if (up == 2 && ssao == 0 && !bloom) return 1;
            if (up >= 3 && ssao >= 1 && bloom) return 2;
            return -1;
        }

        void ApplyQualityPreset(int level)
        {
            ini.Set("pcsx2_gs", "0");
            ini.SetBool("vsync", true);
            ini.SetBool("true_widescreen_3d", true);
            ini.SetBool("keep_hud_43", true);
            if (level == 0) // Ringan / Light
            {
                ini.Set("upscale", "1");
                ini.Set("anisotropy", "4");
                ini.Set("cas_sharpen", "0");
                ini.SetBool("fxaa", false);
                ini.SetInt("present_filter", 0);
                ini.SetInt("sprite_upscale", 0);
                ini.SetBool("mipmaps_3d", true);
                ini.SetInt("ssao", 0);
                ini.SetBool("hdr_bloom", false);
                ini.SetBool("half_pixel_bloom", false);
                ini.SetInt("tonemap", 0);
                ini.SetInt("draw_distance", 0);
                ini.SetBool("disable_motion_blur", false);
                ini.SetInt("depth_fog", 0);
                ini.SetInt("rim_light", 0);
                ini.SetBool("water_contact_fx", false);
                ini.SetBool("vfx_bloom_boost", false);
                ini.SetBool("fix_z_fighting", false);
                ini.SetBool("frame_pacing", true);
            }
            else if (level == 1) // Balanced
            {
                ini.Set("upscale", "2");
                ini.Set("anisotropy", "4");
                ini.Set("cas_sharpen", "0.2");
                ini.SetBool("fxaa", true);
                ini.SetInt("present_filter", 1);
                ini.SetInt("sprite_upscale", 0);
                ini.SetBool("mipmaps_3d", true);
                ini.SetInt("ssao", 0);
                ini.SetBool("hdr_bloom", false);
                ini.SetBool("half_pixel_bloom", true);
                ini.SetInt("tonemap", 0);
                ini.SetInt("draw_distance", 1);
                ini.SetBool("disable_motion_blur", false);
                ini.SetInt("depth_fog", 1);
                ini.SetInt("rim_light", 1);
                ini.SetBool("water_contact_fx", false);
                ini.SetBool("vfx_bloom_boost", false);
                ini.SetBool("fix_z_fighting", true);
                ini.SetBool("frame_pacing", true);
            }
            else // High (3x)
            {
                ini.Set("upscale", "3");
                ini.Set("anisotropy", "8");
                ini.Set("cas_sharpen", "0.35");
                ini.SetBool("fxaa", true);
                ini.SetInt("present_filter", 2);
                ini.SetInt("sprite_upscale", 1);
                ini.SetBool("mipmaps_3d", true);
                ini.SetInt("ssao", 1);
                ini.SetBool("hdr_bloom", true);
                ini.SetBool("half_pixel_bloom", true);
                ini.SetInt("tonemap", 1);
                ini.SetInt("draw_distance", 1);
                ini.SetBool("disable_motion_blur", false);
                ini.SetInt("depth_fog", 1);
                ini.SetInt("rim_light", 1);
                ini.SetBool("water_contact_fx", true);
                ini.SetBool("vfx_bloom_boost", true);
                ini.SetBool("fix_z_fighting", true);
                ini.SetBool("frame_pacing", true);
            }
            ini.Save(iniPath);
            SetStatus(T("Preset grafis disimpan ke basara2.ini.", "Graphics preset saved to basara2.ini."));
        }

        int AutoTuneForPc()
        {
            int level = 0;
            if (gpu.isSoftware || gpu.isIntegratedOrSw)
                level = 0;
            else if (gpu.ramGb >= 7.5 && gpu.cpuCores >= 4)
                level = 2;
            else
                level = 1;
            ApplyQualityPreset(level);
            return level;
        }

        void BrowseGameFile()
        {
            std::string picked;
            if (hasZenity)
            {
                picked = RunCaptureStdout(
                    "zenity --file-selection --title=\"Select SLPM_668.48 or .iso\" "
                    "--file-filter=\"PS2 Game (SLPM_668.48, *.iso) | SLPM_668.48 *.iso *.ISO\" "
                    "--file-filter=\"All files | *\" 2>/dev/null");
            }
            else if (hasKdialog)
            {
                picked = RunCaptureStdout(
                    "kdialog --getopenfilename . \"SLPM_668.48 *.iso *.ISO|PS2 Game\" 2>/dev/null");
            }
            else
            {
                SetStatus(T("zenity/kdialog tidak tersedia. Tempel path file game langsung di kolom input.",
                            "zenity/kdialog not found. Paste the game file path into the input box."), true);
                return;
            }
            if (!picked.empty())
            {
                std::snprintf(gamePathBuf, sizeof(gamePathBuf), "%s", picked.c_str());
                ValidateGamePath();
                SaveState();
                SetStatus(gamePathValid ? T("File game dipilih.", "Game file selected.")
                                        : T("File tidak ditemukan.", "File not found."),
                          !gamePathValid);
            }
        }

        bool IsGameRunning()
        {
            if (childPid <= 0) return false;
            int st = 0;
            pid_t r = waitpid(childPid, &st, WNOHANG);
            if (r == 0) return true;
            childPid = -1;
            return false;
        }

        void StopGame()
        {
            if (childPid > 0)
            {
                kill(childPid, SIGTERM);
                SetStatus(T("Mengirim sinyal berhenti ke game...", "Sent stop signal to game..."));
            }
        }

        void LaunchGame()
        {
            if (IsGameRunning()) return;
            ValidateGamePath();
            if (runnerExe.empty())
            {
                SetStatus(T("Binary ./bin/ps2EntryRunner tidak ditemukan.", "./bin/ps2EntryRunner binary not found."), true);
                return;
            }
            if (!gamePathValid)
            {
                SetStatus(T("Pilih SLPM_668.48 atau file .iso yang valid terlebih dahulu.",
                            "Select a valid SLPM_668.48 or .iso file first."), true);
                return;
            }
            ini.Save(iniPath);
            controls.Save(controlsPath);
            SaveState();

            std::string gameArg = Trim(gamePathBuf);
            std::string isoArg = "--game=" + gameArg;

            pid_t pid = fork();
            if (pid == 0)
            {
                if (chdir(root.c_str()) != 0) {}
                setenv("BASARA_HOST_GS", "1", 1);
                setenv("BASARA_INI_PATH", iniPath.c_str(), 1);
                setenv("BASARA_CONTROLS_PATH", controlsPath.c_str(), 1);
                if (gameIsIso)
                {
                    const char *argv[] = {runnerExe.c_str(), isoArg.c_str(), nullptr};
                    execv(runnerExe.c_str(), const_cast<char *const *>(argv));
                }
                else
                {
                    const char *argv[] = {runnerExe.c_str(), gameArg.c_str(), nullptr};
                    execv(runnerExe.c_str(), const_cast<char *const *>(argv));
                }
                _exit(127);
            }
            else if (pid > 0)
            {
                childPid = pid;
                SetStatus(T("Game diluncurkan!", "Game launched!"));
            }
            else
            {
                SetStatus(T("Gagal menjalankan proses game.", "Failed to fork game process."), true);
            }
        }

        bool BackupSaves(std::string &outName)
        {
            std::error_code ec;
            std::vector<std::string> items;
            for (const char *cand : {"mc0", "mc1", "basara2.ini", "controls.ini"})
            {
                if (fs::exists(root / cand, ec))
                    items.emplace_back(cand);
            }
            if (items.empty())
            {
                SetStatus(T("Belum ada save/config untuk di-backup.", "No saves or config files to back up yet."), true);
                return false;
            }
            fs::path bakDir = root / "backups";
            fs::create_directories(bakDir, ec);
            std::time_t t = std::time(nullptr);
            std::tm tm{};
            localtime_r(&t, &tm);
            char ts[32];
            std::snprintf(ts, sizeof(ts), "%04d%02d%02d_%02d%02d%02d",
                          tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                          tm.tm_hour, tm.tm_min, tm.tm_sec);
            outName = std::string("saves_backup_") + ts + ".tar.gz";
            fs::path dest = bakDir / outName;

            pid_t pid = fork();
            if (pid == 0)
            {
                if (chdir(root.c_str()) != 0) _exit(127);
                std::vector<const char *> argv;
                argv.push_back("tar");
                argv.push_back("-czf");
                argv.push_back(dest.c_str());
                for (const auto &it : items)
                    argv.push_back(it.c_str());
                argv.push_back(nullptr);
                execvp("tar", const_cast<char *const *>(argv.data()));
                _exit(127);
            }
            if (pid < 0) return false;
            int st = 0;
            waitpid(pid, &st, 0);
            const bool ok = WIFEXITED(st) && WEXITSTATUS(st) == 0 && fs::is_regular_file(dest, ec);
            if (ok)
                SetStatus(std::string(T("Backup disimpan: backups/", "Backup saved: backups/")) + outName);
            else
                SetStatus(T("Gagal membuat backup.", "Failed to create backup."), true);
            return ok;
        }
    };

    int RunSelfTest()
    {
        std::printf("[selftest] Basara2_Launcher Linux\n");
        const fs::path tmpIni = "/tmp/basara2_launcher_selftest.ini";
        std::error_code ec;
        fs::remove(tmpIni, ec);

        BasaraIni ini;
        ini.ResetDefaults();
        ini.Set("upscale", "2");
        ini.Set("ui_language", "id");
        ini.SetBool("vsync", true);
        if (!ini.Save(tmpIni))
        {
            std::fprintf(stderr, "[selftest] FAIL: Save temp ini failed\n");
            return 1;
        }
        BasaraIni reloaded;
        if (!reloaded.Load(tmpIni))
        {
            std::fprintf(stderr, "[selftest] FAIL: Reload temp ini failed\n");
            return 1;
        }
        if (reloaded.GetInt("upscale", 0) != 2 || reloaded.Get("ui_language") != "id" || !reloaded.GetBool("vsync", false))
        {
            std::fprintf(stderr, "[selftest] FAIL: Ini round-trip mismatch\n");
            return 1;
        }
        fs::remove(tmpIni, ec);

        LauncherApp app;
        app.iniPath = "/tmp/basara2_launcher_selftest_preset.ini";
        app.ini.ResetDefaults();
        app.gpu = ClassifyGpu("llvmpipe (LLVM 19.1.7, 256 bits)", "Mesa", 16.0, 8);
        if (!app.gpu.isSoftware || app.AutoTuneForPc() != 0)
        {
            std::fprintf(stderr, "[selftest] FAIL: llvmpipe AutoTune mismatch\n");
            return 1;
        }
        app.gpu = ClassifyGpu("AMD Radeon Graphics (vangogh, LLVM 18)", "AMD", 16.0, 8);
        if (!app.gpu.isIntegratedOrSw || app.AutoTuneForPc() != 0)
        {
            std::fprintf(stderr, "[selftest] FAIL: Steam Deck APU AutoTune mismatch\n");
            return 1;
        }
        app.gpu = ClassifyGpu("NVIDIA GeForce RTX 3060/PCIe/SSE2", "NVIDIA Corporation", 16.0, 12);
        if (app.gpu.isIntegratedOrSw || app.AutoTuneForPc() != 2)
        {
            std::fprintf(stderr, "[selftest] FAIL: Discrete RTX AutoTune mismatch\n");
            return 1;
        }
        fs::remove(app.iniPath, ec);

        // ControlsIni round-trip + BackupSaves test
        const fs::path tmpRoot = "/tmp/basara2_selftest_root";
        fs::remove_all(tmpRoot, ec);
        fs::create_directories(tmpRoot / "mc0", ec);
        {
            std::ofstream f(tmpRoot / "mc0" / "dummy.bin");
            f << "ok";
        }
        ControlsIni ctrl;
        ctrl.ApplyWasdPreset();
        ctrl.holdMashEnabled = true;
        ctrl.holdMashMask = 0x8000u;
        if (!ctrl.Save(tmpRoot / "controls.ini"))
        {
            std::fprintf(stderr, "[selftest] FAIL: controls.ini save failed\n");
            return 1;
        }
        ControlsIni ctrl2;
        if (!ctrl2.Load(tmpRoot / "controls.ini") || !ctrl2.holdMashEnabled || ctrl2.holdMashMask != 0x8000u)
        {
            std::fprintf(stderr, "[selftest] FAIL: controls.ini reload mismatch\n");
            return 1;
        }
        LauncherApp bakApp;
        bakApp.root = tmpRoot;
        std::string bakName;
        if (!bakApp.BackupSaves(bakName) || !fs::is_regular_file(tmpRoot / "backups" / bakName, ec))
        {
            std::fprintf(stderr, "[selftest] FAIL: BackupSaves failed\n");
            return 1;
        }
        fs::remove_all(tmpRoot, ec);

        std::printf("STATUS=PASS\n");
        return 0;
    }

    void ApplyBasaraTheme()
    {
        ImGuiStyle &st = ImGui::GetStyle();
        st.WindowRounding = 0.0f;
        st.FrameRounding = 4.0f;
        st.GrabRounding = 4.0f;
        st.FramePadding = ImVec2(10.0f, 6.0f);
        st.ItemSpacing = ImVec2(10.0f, 8.0f);
        ImVec4 *c = st.Colors;
        c[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.08f, 0.11f, 1.00f);
        c[ImGuiCol_ChildBg] = ImVec4(0.10f, 0.11f, 0.15f, 1.00f);
        c[ImGuiCol_FrameBg] = ImVec4(0.15f, 0.16f, 0.22f, 1.00f);
        c[ImGuiCol_FrameBgHovered] = ImVec4(0.22f, 0.23f, 0.30f, 1.00f);
        c[ImGuiCol_Button] = ImVec4(0.20f, 0.22f, 0.29f, 1.00f);
        c[ImGuiCol_ButtonHovered] = ImVec4(0.30f, 0.32f, 0.40f, 1.00f);
        c[ImGuiCol_ButtonActive] = ImVec4(0.68f, 0.14f, 0.18f, 1.00f);
        c[ImGuiCol_CheckMark] = ImVec4(0.93f, 0.77f, 0.40f, 1.00f);
        c[ImGuiCol_SliderGrab] = ImVec4(0.82f, 0.22f, 0.25f, 1.00f);
        c[ImGuiCol_Header] = ImVec4(0.70f, 0.16f, 0.20f, 0.75f);
        c[ImGuiCol_HeaderHovered] = ImVec4(0.80f, 0.20f, 0.24f, 0.85f);
        c[ImGuiCol_Text] = ImVec4(0.95f, 0.94f, 0.90f, 1.00f);
    }
} // namespace

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i)
    {
        if (std::string(argv[i]) == "--selftest")
            return RunSelfTest();
    }

    LauncherApp app;
    app.InitPaths();

    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT);
    InitWindow(900, 620, "Sengoku Basara 2: Heroes - Linux Launcher");
    SetTargetFPS(60);

    const char *glRenderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    const char *glVendor = reinterpret_cast<const char *>(glGetString(GL_VENDOR));
    app.gpu = ClassifyGpu(glRenderer ? glRenderer : "", glVendor ? glVendor : "",
                          ReadSystemRamGb(), std::thread::hardware_concurrency());

    rlImGuiSetup(true);
    ApplyBasaraTheme();

    while (!WindowShouldClose())
    {
        BeginDrawing();
        ClearBackground(Color{18, 20, 28, 255});
        rlImGuiBegin();

        ImGuiIO &io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
        ImGui::Begin("Basara2Launcher", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);

        // Header + Language Toggle
        ImGui::TextColored(ImVec4(0.93f, 0.77f, 0.40f, 1.0f), "SENGOKU BASARA 2: HEROES  |  LINUX x64 LAUNCHER");
        ImGui::SameLine(ImGui::GetWindowWidth() - 160.0f);
        if (ImGui::Button("EN", ImVec2(55, 0))) { app.ini.Set("ui_language", "en"); app.ini.Save(app.iniPath); }
        ImGui::SameLine();
        if (ImGui::Button("ID", ImVec2(55, 0))) { app.ini.Set("ui_language", "id"); app.ini.Save(app.iniPath); }
        ImGui::Separator();

        // Game File Selection
        ImGui::Text("%s", app.T("File Game (SLPM_668.48 atau .iso):", "Game File (SLPM_668.48 or .iso):"));
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 120.0f);
        if (ImGui::InputText("##gamepath", app.gamePathBuf, sizeof(app.gamePathBuf)))
            app.ValidateGamePath();
        ImGui::SameLine();
        if (ImGui::Button(app.T("Pilih File...", "Browse..."), ImVec2(110, 0)))
            app.BrowseGameFile();

        if (app.gamePathValid)
        {
            ImGui::TextColored(ImVec4(0.45f, 0.90f, 0.55f, 1.0f), "%s (%s)",
                               app.T("Siap dijalankan", "Ready to launch"),
                               app.gameIsIso ? "ISO" : "ELF");
        }
        else
        {
            ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.40f, 1.0f), "%s",
                               app.T("File game belum dipilih atau tidak ditemukan.", "Game file not selected or not found."));
        }
        ImGui::TextDisabled("GPU: %s | RAM: %.1f GB", app.gpu.renderer.c_str(), app.gpu.ramGb);
        ImGui::Separator();

        // Presets + Auto-Detect GPU
        ImGui::Text("%s", app.T("Preset Grafis:", "Graphics Preset:"));
        ImGui::SameLine();
        int curPreset = app.CurrentPresetIdx();
        if (curPreset == 0) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.18f, 0.22f, 1.0f));
        if (ImGui::Button(app.T("Ringan (1x)", "Light (1x)"))) app.ApplyQualityPreset(0);
        if (curPreset == 0) ImGui::PopStyleColor();
        ImGui::SameLine();
        if (curPreset == 1) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.18f, 0.22f, 1.0f));
        if (ImGui::Button(app.T("Seimbang (2x)", "Balanced (2x)"))) app.ApplyQualityPreset(1);
        if (curPreset == 1) ImGui::PopStyleColor();
        ImGui::SameLine();
        if (curPreset == 2) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.18f, 0.22f, 1.0f));
        if (ImGui::Button(app.T("Tinggi (3x)", "High (3x)"))) app.ApplyQualityPreset(2);
        if (curPreset == 2) ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button(app.T("Deteksi Otomatis GPU", "Auto-Detect GPU")))
        {
            int lvl = app.AutoTuneForPc();
            app.SetStatus(std::string(app.T("Auto-Tune menerapkan preset: ", "Auto-Tune applied preset: ")) +
                          (lvl == 0 ? "Light (1x)" : (lvl == 1 ? "Balanced (2x)" : "High (3x)")));
        }

        // Settings & Controls tabs
        ImGui::BeginChild("SettingsBox", ImVec2(0, -68.0f), true);
        if (ImGui::BeginTabBar("LauncherTabs"))
        {
            if (ImGui::BeginTabItem(app.T("Pengaturan & Grafis", "Settings & Graphics")))
            {
                if (ImGui::BeginTable("SettingsTbl", 2, ImGuiTableFlags_SizingStretchSame))
                {
                    ImGui::TableNextColumn();
                    ImGui::TextColored(ImVec4(0.93f, 0.77f, 0.40f, 1.0f), "%s", app.T("Tampilan & Bahasa", "Display & Language"));
                    int asp = (app.ini.Get("aspect", "16:9") == "4:3") ? 1 : 0;
                    const char *aspItems[] = {"16:9 (Widescreen)", "4:3 (Classic)"};
                    if (ImGui::Combo(app.T("Rasio Aspek", "Aspect Ratio"), &asp, aspItems, 2))
                        app.ini.Set("aspect", asp == 1 ? "4:3" : "16:9");

                    int up = std::clamp(app.ini.GetInt("upscale", 1), 1, 4);
                    if (ImGui::SliderInt(app.T("Resolusi Internal", "Internal Upscale"), &up, 1, 4, "%dx"))
                        app.ini.SetInt("upscale", up);

                    bool vsync = app.ini.GetBool("vsync", true);
                    if (ImGui::Checkbox("VSync", &vsync)) app.ini.SetBool("vsync", vsync);
                    ImGui::SameLine();
                    bool fs = app.ini.GetBool("fullscreen", false);
                    if (ImGui::Checkbox(app.T("Layar Penuh", "Fullscreen"), &fs)) app.ini.SetBool("fullscreen", fs);

                    std::string tlang = ToLower(app.ini.Get("text_language", "en"));
                    int tIdx = (tlang == "id") ? 1 : ((tlang == "jp") ? 2 : 0);
                    const char *tItems[] = {"English", "Indonesia", "Japanese (Original)"};
                    if (ImGui::Combo(app.T("Bahasa Teks Game", "Game Text Language"), &tIdx, tItems, 3))
                        app.ini.Set("text_language", tIdx == 1 ? "id" : (tIdx == 2 ? "jp" : "en"));

                    std::string slang = ToLower(app.ini.Get("subtitle_lang", "off"));
                    int sIdx = (slang == "en") ? 1 : ((slang == "id") ? 2 : 0);
                    const char *sItems[] = {"Off", "English", "Indonesia"};
                    if (ImGui::Combo(app.T("Subtitle Audio", "Audio Subtitles"), &sIdx, sItems, 3))
                        app.ini.Set("subtitle_lang", sIdx == 1 ? "en" : (sIdx == 2 ? "id" : "off"));

                    ImGui::TableNextColumn();
                    ImGui::TextColored(ImVec4(0.93f, 0.77f, 0.40f, 1.0f), "%s", app.T("Audio, Mod & Komunitas", "Audio, Mods & Community"));
                    float mvol = app.ini.GetFloat("master_volume", 1.0f);
                    if (ImGui::SliderFloat(app.T("Volume Utama", "Master Volume"), &mvol, 0.0f, 1.0f, "%.2f"))
                        app.ini.SetFloat("master_volume", mvol);
                    float bgm = app.ini.GetFloat("bgm_volume", 1.0f);
                    if (ImGui::SliderFloat("BGM Volume", &bgm, 0.0f, 1.0f, "%.2f"))
                        app.ini.SetFloat("bgm_volume", bgm);
                    float sfx = app.ini.GetFloat("sfx_volume", 1.0f);
                    if (ImGui::SliderFloat("SFX Volume", &sfx, 0.0f, 1.0f, "%.2f"))
                        app.ini.SetFloat("sfx_volume", sfx);

                    bool rumble = app.ini.GetBool("rumble", true);
                    if (ImGui::Checkbox(app.T("Getar Kontroler (Rumble)", "Controller Rumble"), &rumble))
                        app.ini.SetBool("rumble", rumble);

                    bool mods = app.ini.GetBool("mods_enabled", true);
                    if (ImGui::Checkbox(app.T("Aktifkan Mod (mods/)", "Enable Mods (mods/)"), &mods))
                        app.ini.SetBool("mods_enabled", mods);

                    bool repTex = app.ini.GetBool("load_replacement_textures", false);
                    if (ImGui::Checkbox(app.T("Tekstur Pengganti HD", "HD Replacement Textures"), &repTex))
                        app.ini.SetBool("load_replacement_textures", repTex);

                    bool drpc = app.ini.GetBool("discord_rpc", false);
                    if (ImGui::Checkbox("Discord Rich Presence", &drpc))
                        app.ini.SetBool("discord_rpc", drpc);

                    ImGui::EndTable();
                }

                ImGui::Separator();
                ImGui::Text("%s", app.T("Folder & Alat:", "Folders & Tools:"));
                ImGui::SameLine();
                if (ImGui::Button("mods")) OpenFolderXdg(app.root / "mods");
                ImGui::SameLine();
                if (ImGui::Button("textures"))
                {
                    fs::path texDir = app.root / "mods" / "english_ui" / "textures";
                    OpenFolderXdg(fs::exists(texDir) ? texDir : (app.root / "mods"));
                }
                ImGui::SameLine();
                if (ImGui::Button("04_LOGS")) OpenFolderXdg(app.root / "04_LOGS");
                ImGui::SameLine();
                if (ImGui::Button("mc0")) OpenFolderXdg(app.root / "mc0");
                ImGui::SameLine();
                if (ImGui::Button(app.T("Backup Save", "Backup Saves")))
                {
                    std::string bak;
                    app.BackupSaves(bak);
                }
                ImGui::SameLine();
                if (ImGui::Button("Join Discord")) OpenUrlXdg("https://discord.gg/xfsFZ8ncz");
                ImGui::SameLine();
                if (ImGui::Button(app.T("Simpan", "Save")))
                {
                    app.ini.Save(app.iniPath);
                    app.controls.Save(app.controlsPath);
                    app.SaveState();
                    app.SetStatus(app.T("Pengaturan disimpan.", "Settings saved."));
                }
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem(app.T("Kontrol (controls.ini)", "Controls (controls.ini)")))
            {
                if (ImGui::Button("Default")) { app.controls.ResetDefaults(); app.controls.Save(app.controlsPath); app.SetStatus("Controls: Default"); }
                ImGui::SameLine();
                if (ImGui::Button("WASD Modern")) { app.controls.ApplyWasdPreset(); app.controls.Save(app.controlsPath); app.SetStatus("Controls: WASD Modern"); }
                ImGui::SameLine();
                if (ImGui::Button("PC + Mouse")) { app.controls.ApplyPcMousePreset(); app.controls.Save(app.controlsPath); app.SetStatus("Controls: PC + Mouse"); }
                ImGui::SameLine();
                if (ImGui::Checkbox("Turbo (Hold-Mash)", &app.controls.holdMashEnabled))
                {
                    if (app.controls.holdMashEnabled && app.controls.holdMashMask == 0u)
                        app.controls.holdMashMask = 0x8000u;
                }
                ImGui::SameLine();
                if (ImGui::Button(app.T("Simpan Kontrol", "Save Controls")))
                {
                    app.controls.Save(app.controlsPath);
                    app.SetStatus(app.T("controls.ini disimpan.", "controls.ini saved."));
                }

                if (ImGui::BeginTable("CtrlTbl", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY))
                {
                    ImGui::TableSetupColumn(app.T("Aksi", "Action"), ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn(app.T("Utama (KeyCode)", "Primary (KeyCode)"), ImGuiTableColumnFlags_WidthFixed, 155.0f);
                    ImGui::TableSetupColumn(app.T("Sekunder", "Secondary"), ImGuiTableColumnFlags_WidthFixed, 130.0f);
                    ImGui::TableSetupColumn("Gamepad", ImGuiTableColumnFlags_WidthFixed, 95.0f);
                    ImGui::TableHeadersRow();
                    for (size_t i = 0; i < kControlActions.size(); ++i)
                    {
                        ImGui::TableNextRow();
                        ImGui::PushID(static_cast<int>(i));
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(app.IsIndonesian() ? kControlActions[i].labelId : kControlActions[i].labelEn);
                        ImGui::TableNextColumn();
                        ImGui::SetNextItemWidth(70.0f);
                        ImGui::InputInt("##p", &app.controls.bindings[i].primary, 0, 0);
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", KeyNameShort(app.controls.bindings[i].primary).c_str());
                        ImGui::TableNextColumn();
                        ImGui::SetNextItemWidth(65.0f);
                        ImGui::InputInt("##s", &app.controls.bindings[i].secondary, 0, 0);
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", KeyNameShort(app.controls.bindings[i].secondary).c_str());
                        ImGui::TableNextColumn();
                        ImGui::SetNextItemWidth(70.0f);
                        ImGui::InputInt("##g", &app.controls.bindings[i].pad, 0, 0);
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();

        // Bottom CTA bar
        const bool running = app.IsGameRunning();
        ImGui::PushStyleColor(ImGuiCol_Button, running ? ImVec4(0.55f, 0.22f, 0.14f, 1.0f) : ImVec4(0.76f, 0.14f, 0.18f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, running ? ImVec4(0.68f, 0.28f, 0.18f, 1.0f) : ImVec4(0.88f, 0.18f, 0.22f, 1.0f));
        if (ImGui::Button(running ? app.T("HENTIKAN GAME", "STOP GAME") : app.T("MAIN (PLAY)", "PLAY"), ImVec2(210, 44)))
        {
            if (running) app.StopGame();
            else app.LaunchGame();
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        if (!app.statusMsg.empty())
        {
            ImGui::TextColored(app.statusError ? ImVec4(0.95f, 0.45f, 0.40f, 1.0f) : ImVec4(0.65f, 0.90f, 0.65f, 1.0f),
                               "%s", app.statusMsg.c_str());
        }

        ImGui::End();
        rlImGuiEnd();
        EndDrawing();
    }

    rlImGuiShutdown();
    CloseWindow();
    return 0;
}
