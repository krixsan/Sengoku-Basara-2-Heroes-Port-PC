#pragma once

#include "runtime/recomp_launcher.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

namespace ps2x::audio
{
    void setMasterAudioVolume(float volume);
    float getMasterAudioVolume();
}

namespace ps2x::spu2
{
    void setCoreGain(int core, float gain);
    float coreGain(int core);
}

namespace basara::settings
{
    inline std::atomic<int> g_aspectMode{0};          // 0 = 4:3, 1 = 16:9, 2 = Fill, 3 = 21:9
    inline std::atomic<bool> g_trueWidescreen3d{true}; // Hor+ 3D projection widen in 16:9
    inline std::atomic<bool> g_keepHud43{true};        // Center 2D HUD sprites inside 4:3 safe zone
    inline std::atomic<bool> g_halfPixelBloom{true};   // Shift upscaled RT post-process samples (+0.5px GS alignment)
    inline std::atomic<float> g_casSharpen{0.0f};      // 0.0 .. 1.0 AMD CAS present sharpening
    inline std::atomic<int> g_anisotropy{0};           // 0, 2, 4, 8, 16 anisotropic filtering
    inline std::atomic<bool> g_fxaa{false};            // FXAA anti-aliasing post-process
    inline std::atomic<bool> g_shadeBoost{false};      // ShadeBoost color grading
    inline std::atomic<int> g_brightness{50};          // 0 .. 100 (50 = neutral)
    inline std::atomic<int> g_contrast{50};            // 0 .. 100 (50 = neutral)
    inline std::atomic<int> g_saturation{50};          // 0 .. 100 (50 = neutral)
    inline std::atomic<int> g_gamma{50};               // 10 .. 100 (50 = neutral)
    inline std::atomic<bool> g_pauseOnMenu{true};      // Pause EE & WASAPI audio while F1 menu is open
    inline std::atomic<float> g_upscale{2.0f};         // 0.5 .. 8.0 internal GS scale
    inline std::atomic<bool> g_vsync{true};
    inline std::atomic<bool> g_fullscreen{true};
    inline std::atomic<float> g_masterVolume{1.0f};    // 0.0 .. 1.0
    inline std::atomic<float> g_bgmVolume{1.0f};       // 0.0 .. 1.0 (SPU2 Core 0)
    inline std::atomic<float> g_sfxVolume{1.0f};       // 0.0 .. 1.0 (SPU2 Core 1)
    inline std::atomic<bool> g_rumble{true};
    inline std::atomic<bool> g_p2FirstGamepad{false};
    inline std::atomic<float> g_stickDeadzone{0.08f};  // 0.0 .. 0.40 analog stick deadzone
    inline std::atomic<float> g_stickScale{1.0f};      // 0.50 .. 2.00 analog stick sensitivity
    inline std::atomic<bool> g_autoBugCapture{false};  // Auto Black-Box anomaly/stutter/hang bug bundles
    inline std::atomic<bool> g_pineEnabled{false};     // Opt-in PCSX2-compatible PINE IPC server (localhost TCP)
    inline std::atomic<int> g_pineSlot{28011};         // PINE TCP port / slot (default 28011)
    inline std::atomic<bool> g_dumpTextures{false};    // Dump hashed PNG textures to textures/<serial>/dumps/
    inline std::atomic<bool> g_loadReplacementTextures{false}; // Load HD replacement PNGs from textures/<serial>/replacements/
    inline std::atomic<int> g_pcsx2GsMode{0};         // 0 = OpenGL, 1 = PCSX2 Vulkan (don_gs.dll), 2 = PCSX2 SW (don_gs.dll)
    inline std::atomic<int> g_pcsx2Blending{1};       // 0=Min, 1=Basic, 2=Med, 3=High, 4=Full, 5=Max
    inline std::atomic<int> g_pcsx2TexPreload{2};     // 0=Off, 1=Partial, 2=Full
    inline std::atomic<int> g_pcsx2Dithering{2};      // 0=Off, 1=Scaled, 2=Unscaled
    inline std::atomic<int> g_pcsx2RoundSprite{0};    // 0=Off, 1=Half, 2=Full
    inline std::atomic<bool> g_pcsx2AlignSprite{false};
    inline std::atomic<bool> g_pcsx2MergePpSprite{false};
    inline std::atomic<int> g_pcsx2TrilinearFilter{-1}; // -1=Auto, 0=Off, 1=PS2, 2=Forced
    inline std::atomic<bool> g_mouseCamera{false};     // Mouse Look -> Right Stick on Port 1
    inline std::atomic<float> g_mouseSensitivity{1.0f}; // 0.10 .. 3.00 mouse look multiplier
    inline std::atomic<bool> g_mouseInvertY{false};
    inline std::atomic<bool> g_modsEnabled{true};      // Non-destructive mods/ AFS + texture overlay
    inline std::atomic<int> g_subtitleLang{1};         // 0=off, 1=id, 2=en
    inline std::atomic<bool> g_logAudioClips{false};   // Debug trace played CRI ADXF/ADXT clip keys
    inline std::atomic<int> g_postPreset{0};           // 0=Modern, 1=Vibrant, 2=CRT, 3=Classic
    inline std::atomic<bool> g_discordRpc{false};      // Opt-in Discord Rich Presence named pipe client
    inline std::atomic<int> g_presentFilter{1};        // 0=Bilinear, 1=Lanczos, 2=FSR1
    inline std::atomic<int> g_spriteUpscale{0};        // 0=Off, 1=Super-xBR
    inline std::atomic<bool> g_mipmaps3d{true};        // Auto-mipmaps + trilinear filtering on 3D textures
    inline std::atomic<int> g_ssao{0};                 // 0=Off, 1=Low, 2=High (depth-buffer SSAO pre-HUD)
    inline std::atomic<bool> g_hdrBloom{false};        // Dual-Kawase HDR Bloom (pre-HUD)
    inline std::atomic<int> g_tonemap{0};              // 0=Off, 1=ACES, 2=Filmic
    inline std::atomic<int> g_drawDistance{0};         // 0=Default (1.0x), 1=Extended (1.25x), 2=Far (1.5x)
    inline std::atomic<bool> g_disableMotionBlur{false}; // Suppress PS2 cFILTER frame ghosting / radial blur
    inline std::atomic<int> g_uiLanguage{1};           // 1=id (Bahasa Indonesia), 2=en (English) for F1/HUD/RPC
    inline std::atomic<int> g_textLanguage{1};         // 0=jp (Original), 1=id (Indonesia), 2=en (English)
    inline std::atomic<bool> g_logUntranslatedStrings{false}; // Log untranslated FPK message IDs to 04_LOGS/
    inline std::atomic<int> g_cameraFov{100};          // 85 .. 135 (%) 3D camera FOV scale (100 = default)
    inline std::atomic<int> g_rumbleStrength{100};     // 10 .. 100 (%) XInput vibration strength
    inline std::atomic<bool> g_fmvBlurSidebars{true};  // Render soft ambient sidebars on 4:3 FMV in widescreen
    inline std::atomic<bool> g_fastForward{false};     // Fast-Forward Turbo toggle
    inline std::atomic<int> g_fastForwardSpeed{2};     // 2 .. 4x Fast-Forward speed multiplier
    inline std::atomic<bool> g_fastForwardHeld{false}; // Runtime Tab hold fast-forward state
    inline std::atomic<int> g_depthFog{0};             // 0=Off, 1=Auto Per-Stage, 2=Atmospheric
    inline std::atomic<int> g_rimLight{0};             // 0=Off, 1=Subtle, 2=Bold
    inline std::atomic<bool> g_waterContactFx{false};  // Contact crevice shadow + wet surface sheen
    inline std::atomic<bool> g_vfxBloomBoost{false};   // Chromatic elemental VFX bloom emphasis
    inline std::atomic<bool> g_fixZFighting{false};    // Sub-step Z precision + overlay depth disambiguation
    inline std::atomic<bool> g_framePacing{true};      // Even 59.94 Hz NTSC VBlank clock pacing
    inline std::atomic<bool> g_inBattleState{false};   // Runtime live state: inside 3D battle
    inline std::atomic<uint32_t> g_currentStageId{0};  // Runtime live state: active stage ID (0x51C1AC)
    inline std::atomic<bool> g_uiOverlayVisible{false};
    inline std::atomic<uint64_t> g_textureReloadSeq{0};
    inline std::atomic<uint64_t> g_modsReloadSeq{0};
    inline std::atomic<bool> g_fullscreenToggleReq{false};
    inline std::atomic<uint64_t> g_3dMatrixCalls{0};
    inline std::atomic<bool> g_active3dScene{false};
    inline std::once_flag g_initOnce;
    inline std::mutex g_fileMutex;

    inline std::string iniPath()
    {
        if (const char *custom = std::getenv("BASARA_INI_PATH"); custom && *custom)
        {
            return std::string(custom);
        }
        return basara::recomp_launcher::dataPath("basara2.ini").string();
    }

    inline std::string trimCopy(const std::string &s)
    {
        size_t b = 0;
        while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b])))
        {
            ++b;
        }
        size_t e = s.size();
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        {
            --e;
        }
        return s.substr(b, e - b);
    }

    inline std::string lowerCopy(std::string s)
    {
        for (char &ch : s)
        {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return s;
    }

    inline bool parseBoolStr(const std::string &v, bool fallback)
    {
        const std::string l = lowerCopy(trimCopy(v));
        if (l == "1" || l == "true" || l == "yes" || l == "on")
        {
            return true;
        }
        if (l == "0" || l == "false" || l == "no" || l == "off")
        {
            return false;
        }
        return fallback;
    }

    inline int parseAspectStr(const std::string &v, int fallback)
    {
        const std::string l = lowerCopy(trimCopy(v));
        if (l == "4:3" || l == "0")
        {
            return 0;
        }
        if (l == "16:9" || l == "1" || l == "wide" || l == "widescreen")
        {
            return 1;
        }
        if (l == "fill" || l == "stretch" || l == "2")
        {
            return 2;
        }
        if (l == "21:9" || l == "ultrawide" || l == "uw" || l == "3")
        {
            return 3;
        }
        return fallback;
    }

    inline const char *aspectModeName(int mode)
    {
        switch (mode)
        {
        case 1:
            return "16:9";
        case 2:
            return "fill";
        case 3:
            return "21:9";
        default:
            return "4:3";
        }
    }

    inline bool loadIniFile(std::string *outStatus = nullptr)
    {
        std::lock_guard<std::mutex> lock(g_fileMutex);
        const std::string path = iniPath();
        std::ifstream in(path);
        if (!in.is_open())
        {
            if (outStatus)
            {
                *outStatus = "Using defaults (no " + path + " yet)";
            }
            return false;
        }

        std::string line;
        while (std::getline(in, line))
        {
            const size_t hash = line.find_first_of("#;");
            if (hash != std::string::npos)
            {
                line = line.substr(0, hash);
            }
            line = trimCopy(line);
            if (line.empty() || line.front() == '[')
            {
                continue;
            }
            const size_t eq = line.find('=');
            if (eq == std::string::npos)
            {
                continue;
            }
            const std::string k = lowerCopy(trimCopy(line.substr(0, eq)));
            const std::string v = trimCopy(line.substr(eq + 1));

            if (k == "aspect")
            {
                g_aspectMode.store(parseAspectStr(v, 0), std::memory_order_relaxed);
            }
            else if (k == "true_widescreen_3d")
            {
                g_trueWidescreen3d.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "keep_hud_43")
            {
                g_keepHud43.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "half_pixel_bloom")
            {
                g_halfPixelBloom.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "cas_sharpen")
            {
                const float sh = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.0f, 1.0f);
                g_casSharpen.store(sh, std::memory_order_relaxed);
            }
            else if (k == "anisotropy")
            {
                const int a = std::clamp(std::atoi(v.c_str()), 0, 16);
                const int snapped = (a <= 1) ? 0 : (a < 4 ? 2 : (a < 8 ? 4 : (a < 16 ? 8 : 16)));
                g_anisotropy.store(snapped, std::memory_order_relaxed);
            }
            else if (k == "fxaa")
            {
                g_fxaa.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "shade_boost")
            {
                g_shadeBoost.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "brightness")
            {
                g_brightness.store(std::clamp(std::atoi(v.c_str()), 0, 100), std::memory_order_relaxed);
            }
            else if (k == "contrast")
            {
                g_contrast.store(std::clamp(std::atoi(v.c_str()), 0, 100), std::memory_order_relaxed);
            }
            else if (k == "saturation")
            {
                g_saturation.store(std::clamp(std::atoi(v.c_str()), 0, 100), std::memory_order_relaxed);
            }
            else if (k == "gamma")
            {
                g_gamma.store(std::clamp(std::atoi(v.c_str()), 10, 100), std::memory_order_relaxed);
            }
            else if (k == "pause_on_menu")
            {
                g_pauseOnMenu.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "upscale")
            {
                const float s = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.5f, 8.0f);
                g_upscale.store(s, std::memory_order_relaxed);
            }
            else if (k == "vsync")
            {
                g_vsync.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "fullscreen")
            {
                g_fullscreen.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "master_volume")
            {
                const float vol = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.0f, 1.0f);
                g_masterVolume.store(vol, std::memory_order_relaxed);
            }
            else if (k == "bgm_volume")
            {
                const float vol = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.0f, 1.0f);
                g_bgmVolume.store(vol, std::memory_order_relaxed);
            }
            else if (k == "sfx_volume")
            {
                const float vol = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.0f, 1.0f);
                g_sfxVolume.store(vol, std::memory_order_relaxed);
            }
            else if (k == "rumble")
            {
                g_rumble.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "p2_first_gamepad")
            {
                g_p2FirstGamepad.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "stick_deadzone")
            {
                const float dz = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.0f, 0.40f);
                g_stickDeadzone.store(dz, std::memory_order_relaxed);
            }
            else if (k == "stick_scale")
            {
                const float sc = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.50f, 2.00f);
                g_stickScale.store(sc, std::memory_order_relaxed);
            }
            else if (k == "auto_bug_capture")
            {
                g_autoBugCapture.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "pine_enabled")
            {
                g_pineEnabled.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "pine_slot")
            {
                const int slot = std::clamp(std::atoi(v.c_str()), 1024, 65535);
                g_pineSlot.store(slot, std::memory_order_relaxed);
            }
            else if (k == "dump_textures")
            {
                g_dumpTextures.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "load_replacement_textures")
            {
                g_loadReplacementTextures.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "pcsx2_gs")
            {
                const std::string lv = lowerCopy(v);
                if (lv == "vulkan" || lv == "vk")
                    g_pcsx2GsMode.store(1, std::memory_order_relaxed);
                else if (lv == "sw" || lv == "software")
                    g_pcsx2GsMode.store(2, std::memory_order_relaxed);
                else
                    g_pcsx2GsMode.store(std::clamp(std::atoi(v.c_str()), 0, 2), std::memory_order_relaxed);
            }
            else if (k == "pcsx2_blending")
            {
                g_pcsx2Blending.store(std::clamp(std::atoi(v.c_str()), 0, 5), std::memory_order_relaxed);
            }
            else if (k == "pcsx2_tex_preload")
            {
                g_pcsx2TexPreload.store(std::clamp(std::atoi(v.c_str()), 0, 2), std::memory_order_relaxed);
            }
            else if (k == "pcsx2_dithering")
            {
                g_pcsx2Dithering.store(std::clamp(std::atoi(v.c_str()), 0, 2), std::memory_order_relaxed);
            }
            else if (k == "pcsx2_round_sprite")
            {
                g_pcsx2RoundSprite.store(std::clamp(std::atoi(v.c_str()), 0, 2), std::memory_order_relaxed);
            }
            else if (k == "pcsx2_align_sprite")
            {
                g_pcsx2AlignSprite.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "pcsx2_merge_pp_sprite")
            {
                g_pcsx2MergePpSprite.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "pcsx2_trilinear_filter")
            {
                g_pcsx2TrilinearFilter.store(std::clamp(std::atoi(v.c_str()), -1, 2), std::memory_order_relaxed);
            }
            else if (k == "mouse_camera")
            {
                g_mouseCamera.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "mouse_sensitivity")
            {
                g_mouseSensitivity.store(std::clamp(static_cast<float>(std::atof(v.c_str())), 0.10f, 3.00f), std::memory_order_relaxed);
            }
            else if (k == "mouse_invert_y")
            {
                g_mouseInvertY.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "mods_enabled")
            {
                g_modsEnabled.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "subtitle_lang")
            {
                const std::string lv = lowerCopy(v);
                int sl = 0;
                if (lv == "id" || lv == "1") sl = 1;
                else if (lv == "en" || lv == "2") sl = 2;
                g_subtitleLang.store(sl, std::memory_order_relaxed);
            }
            else if (k == "log_audio_clips")
            {
                g_logAudioClips.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "post_preset")
            {
                const std::string lv = lowerCopy(v);
                int pp = 0;
                if (lv == "vibrant" || lv == "1") pp = 1;
                else if (lv == "crt" || lv == "2") pp = 2;
                else if (lv == "classic" || lv == "soft" || lv == "3") pp = 3;
                else pp = std::clamp(std::atoi(v.c_str()), 0, 3);
                g_postPreset.store(pp, std::memory_order_relaxed);
            }
            else if (k == "discord_rpc")
            {
                g_discordRpc.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "present_filter")
            {
                const std::string lv = lowerCopy(v);
                int pf = 1;
                if (lv == "bilinear" || lv == "0") pf = 0;
                else if (lv == "lanczos" || lv == "1") pf = 1;
                else if (lv == "fsr" || lv == "fsr1" || lv == "2") pf = 2;
                else pf = std::clamp(std::atoi(v.c_str()), 0, 2);
                g_presentFilter.store(pf, std::memory_order_relaxed);
            }
            else if (k == "sprite_upscale")
            {
                const std::string lv = lowerCopy(v);
                int su = 0;
                if (lv == "super-xbr" || lv == "xbr" || lv == "on" || lv == "true" || lv == "1") su = 1;
                else if (lv == "off" || lv == "false" || lv == "0") su = 0;
                else su = std::clamp(std::atoi(v.c_str()), 0, 1);
                g_spriteUpscale.store(su, std::memory_order_relaxed);
            }
            else if (k == "mipmaps_3d")
            {
                g_mipmaps3d.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "ssao")
            {
                const std::string lv = lowerCopy(v);
                int ao = 0;
                if (lv == "off" || lv == "0") ao = 0;
                else if (lv == "low" || lv == "1") ao = 1;
                else if (lv == "high" || lv == "2") ao = 2;
                else ao = std::clamp(std::atoi(v.c_str()), 0, 2);
                g_ssao.store(ao, std::memory_order_relaxed);
            }
            else if (k == "hdr_bloom")
            {
                g_hdrBloom.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "tonemap")
            {
                const std::string lv = lowerCopy(v);
                int tm = 0;
                if (lv == "off" || lv == "0") tm = 0;
                else if (lv == "aces" || lv == "1") tm = 1;
                else if (lv == "filmic" || lv == "2") tm = 2;
                else tm = std::clamp(std::atoi(v.c_str()), 0, 2);
                g_tonemap.store(tm, std::memory_order_relaxed);
            }
            else if (k == "draw_distance")
            {
                const std::string lv = lowerCopy(v);
                int dd = 0;
                if (lv == "default" || lv == "0") dd = 0;
                else if (lv == "extended" || lv == "1") dd = 1;
                else if (lv == "far" || lv == "2") dd = 2;
                else dd = std::clamp(std::atoi(v.c_str()), 0, 2);
                g_drawDistance.store(dd, std::memory_order_relaxed);
            }
            else if (k == "disable_motion_blur")
            {
                g_disableMotionBlur.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "ui_language")
            {
                const std::string lv = lowerCopy(v);
                int ul = 1;
                if (lv == "en" || lv == "english" || lv == "2") ul = 2;
                else if (lv == "id" || lv == "indonesia" || lv == "1") ul = 1;
                g_uiLanguage.store(ul, std::memory_order_relaxed);
            }
            else if (k == "text_language")
            {
                const std::string lv = lowerCopy(v);
                int tl = 0;
                if (lv == "id" || lv == "indonesia" || lv == "1") tl = 1;
                else if (lv == "en" || lv == "english" || lv == "2") tl = 2;
                else tl = 0;
                g_textLanguage.store(tl, std::memory_order_relaxed);
            }
            else if (k == "log_untranslated_strings")
            {
                g_logUntranslatedStrings.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "camera_fov")
            {
                g_cameraFov.store(std::clamp(std::atoi(v.c_str()), 85, 135), std::memory_order_relaxed);
            }
            else if (k == "rumble_strength")
            {
                g_rumbleStrength.store(std::clamp(std::atoi(v.c_str()), 10, 100), std::memory_order_relaxed);
            }
            else if (k == "fmv_blur_sidebars")
            {
                g_fmvBlurSidebars.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
            else if (k == "fast_forward")
            {
                g_fastForward.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "fast_forward_speed")
            {
                g_fastForwardSpeed.store(std::clamp(std::atoi(v.c_str()), 2, 4), std::memory_order_relaxed);
            }
            else if (k == "depth_fog")
            {
                const std::string lv = lowerCopy(v);
                int m = (lv == "off" || lv == "0") ? 0
                      : ((lv == "auto" || lv == "1") ? 1
                      : ((lv == "strong" || lv == "atmospheric" || lv == "2") ? 2 : std::clamp(std::atoi(v.c_str()), 0, 2)));
                g_depthFog.store(m, std::memory_order_relaxed);
            }
            else if (k == "rim_light")
            {
                const std::string lv = lowerCopy(v);
                int m = (lv == "off" || lv == "0") ? 0
                      : ((lv == "subtle" || lv == "1") ? 1
                      : ((lv == "bold" || lv == "2") ? 2 : std::clamp(std::atoi(v.c_str()), 0, 2)));
                g_rimLight.store(m, std::memory_order_relaxed);
            }
            else if (k == "water_contact_fx")
            {
                g_waterContactFx.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "vfx_bloom_boost")
            {
                g_vfxBloomBoost.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "fix_z_fighting")
            {
                g_fixZFighting.store(parseBoolStr(v, false), std::memory_order_relaxed);
            }
            else if (k == "frame_pacing")
            {
                g_framePacing.store(parseBoolStr(v, true), std::memory_order_relaxed);
            }
        }
        if (outStatus)
        {
            *outStatus = "Loaded " + path;
        }
        return true;
    }

    inline bool saveIniFile(std::string *outStatus = nullptr)
    {
        std::lock_guard<std::mutex> lock(g_fileMutex);
        const std::string path = iniPath();
        {
            const std::filesystem::path p(path);
            if (p.has_parent_path())
            {
                std::error_code ec;
                std::filesystem::create_directories(p.parent_path(), ec);
            }
        }
        std::ofstream out(path, std::ios::out | std::ios::trunc);
        if (!out.is_open())
        {
            if (outStatus)
            {
                *outStatus = "Failed to write " + path;
            }
            return false;
        }
        out << "[Settings]\n";
        out << "aspect=" << aspectModeName(g_aspectMode.load(std::memory_order_relaxed)) << "\n";
        out << "true_widescreen_3d=" << (g_trueWidescreen3d.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "keep_hud_43=" << (g_keepHud43.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "half_pixel_bloom=" << (g_halfPixelBloom.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "cas_sharpen=" << g_casSharpen.load(std::memory_order_relaxed) << "\n";
        out << "anisotropy=" << g_anisotropy.load(std::memory_order_relaxed) << "\n";
        out << "fxaa=" << (g_fxaa.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "shade_boost=" << (g_shadeBoost.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "brightness=" << g_brightness.load(std::memory_order_relaxed) << "\n";
        out << "contrast=" << g_contrast.load(std::memory_order_relaxed) << "\n";
        out << "saturation=" << g_saturation.load(std::memory_order_relaxed) << "\n";
        out << "gamma=" << g_gamma.load(std::memory_order_relaxed) << "\n";
        out << "pause_on_menu=" << (g_pauseOnMenu.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "upscale=" << g_upscale.load(std::memory_order_relaxed) << "\n";
        out << "vsync=" << (g_vsync.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "fullscreen=" << (g_fullscreen.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "master_volume=" << g_masterVolume.load(std::memory_order_relaxed) << "\n";
        out << "bgm_volume=" << g_bgmVolume.load(std::memory_order_relaxed) << "\n";
        out << "sfx_volume=" << g_sfxVolume.load(std::memory_order_relaxed) << "\n";
        out << "rumble=" << (g_rumble.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "p2_first_gamepad=" << (g_p2FirstGamepad.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "stick_deadzone=" << g_stickDeadzone.load(std::memory_order_relaxed) << "\n";
        out << "stick_scale=" << g_stickScale.load(std::memory_order_relaxed) << "\n";
        out << "auto_bug_capture=" << (g_autoBugCapture.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "pine_enabled=" << (g_pineEnabled.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "pine_slot=" << g_pineSlot.load(std::memory_order_relaxed) << "\n";
        out << "dump_textures=" << (g_dumpTextures.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "load_replacement_textures=" << (g_loadReplacementTextures.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "pcsx2_gs=" << g_pcsx2GsMode.load(std::memory_order_relaxed) << "\n";
        out << "pcsx2_blending=" << g_pcsx2Blending.load(std::memory_order_relaxed) << "\n";
        out << "pcsx2_tex_preload=" << g_pcsx2TexPreload.load(std::memory_order_relaxed) << "\n";
        out << "pcsx2_dithering=" << g_pcsx2Dithering.load(std::memory_order_relaxed) << "\n";
        out << "pcsx2_round_sprite=" << g_pcsx2RoundSprite.load(std::memory_order_relaxed) << "\n";
        out << "pcsx2_align_sprite=" << (g_pcsx2AlignSprite.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "pcsx2_merge_pp_sprite=" << (g_pcsx2MergePpSprite.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "pcsx2_trilinear_filter=" << g_pcsx2TrilinearFilter.load(std::memory_order_relaxed) << "\n";
        out << "mouse_camera=" << (g_mouseCamera.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "mouse_sensitivity=" << g_mouseSensitivity.load(std::memory_order_relaxed) << "\n";
        out << "mouse_invert_y=" << (g_mouseInvertY.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "mods_enabled=" << (g_modsEnabled.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        {
            const int sl = g_subtitleLang.load(std::memory_order_relaxed);
            out << "subtitle_lang=" << (sl == 1 ? "id" : (sl == 2 ? "en" : "off")) << "\n";
        }
        out << "log_audio_clips=" << (g_logAudioClips.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "post_preset=" << g_postPreset.load(std::memory_order_relaxed) << "\n";
        out << "discord_rpc=" << (g_discordRpc.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "present_filter=" << g_presentFilter.load(std::memory_order_relaxed) << "\n";
        out << "sprite_upscale=" << g_spriteUpscale.load(std::memory_order_relaxed) << "\n";
        out << "mipmaps_3d=" << (g_mipmaps3d.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "ssao=" << g_ssao.load(std::memory_order_relaxed) << "\n";
        out << "hdr_bloom=" << (g_hdrBloom.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "tonemap=" << g_tonemap.load(std::memory_order_relaxed) << "\n";
        out << "draw_distance=" << g_drawDistance.load(std::memory_order_relaxed) << "\n";
        out << "disable_motion_blur=" << (g_disableMotionBlur.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "ui_language=" << (g_uiLanguage.load(std::memory_order_relaxed) == 2 ? "en" : "id") << "\n";
        {
            const int tl = g_textLanguage.load(std::memory_order_relaxed);
            out << "text_language=" << (tl == 1 ? "id" : (tl == 2 ? "en" : "jp")) << "\n";
        }
        out << "log_untranslated_strings=" << (g_logUntranslatedStrings.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "camera_fov=" << g_cameraFov.load(std::memory_order_relaxed) << "\n";
        out << "rumble_strength=" << g_rumbleStrength.load(std::memory_order_relaxed) << "\n";
        out << "fmv_blur_sidebars=" << (g_fmvBlurSidebars.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "fast_forward=" << (g_fastForward.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "fast_forward_speed=" << g_fastForwardSpeed.load(std::memory_order_relaxed) << "\n";
        out << "depth_fog=" << g_depthFog.load(std::memory_order_relaxed) << "\n";
        out << "rim_light=" << g_rimLight.load(std::memory_order_relaxed) << "\n";
        out << "water_contact_fx=" << (g_waterContactFx.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "vfx_bloom_boost=" << (g_vfxBloomBoost.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "fix_z_fighting=" << (g_fixZFighting.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out << "frame_pacing=" << (g_framePacing.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
        out.flush();
        if (outStatus)
        {
            *outStatus = "Saved " + path;
        }
        return true;
    }

    inline void applyEnvOverrides()
    {
        if (const char *w = std::getenv("BASARA_WIDESCREEN"); w && *w)
        {
            if (w[0] == '1')
            {
                g_aspectMode.store(1, std::memory_order_relaxed);
            }
        }
        if (const char *a = std::getenv("BASARA_ASPECT"); a && *a)
        {
            g_aspectMode.store(parseAspectStr(a, g_aspectMode.load(std::memory_order_relaxed)), std::memory_order_relaxed);
        }
        if (const char *w3d = std::getenv("BASARA_WIDESCREEN_3D"); w3d && *w3d)
        {
            g_trueWidescreen3d.store(parseBoolStr(w3d, true), std::memory_order_relaxed);
        }
        if (const char *hud = std::getenv("BASARA_HUD_43"); hud && *hud)
        {
            g_keepHud43.store(parseBoolStr(hud, true), std::memory_order_relaxed);
        }
        if (const char *hpb = std::getenv("BASARA_HALF_PIXEL_BLOOM"); hpb && *hpb)
        {
            g_halfPixelBloom.store(parseBoolStr(hpb, true), std::memory_order_relaxed);
        }
        if (const char *cas = std::getenv("BASARA_CAS_SHARPEN"); cas && *cas)
        {
            g_casSharpen.store(std::clamp(static_cast<float>(std::atof(cas)), 0.0f, 1.0f), std::memory_order_relaxed);
        }
        if (const char *an = std::getenv("BASARA_ANISO"); an && *an)
        {
            const int a = std::clamp(std::atoi(an), 0, 16);
            const int snapped = (a <= 1) ? 0 : (a < 4 ? 2 : (a < 8 ? 4 : (a < 16 ? 8 : 16)));
            g_anisotropy.store(snapped, std::memory_order_relaxed);
        }
        if (const char *fx = std::getenv("BASARA_FXAA"); fx && *fx)
        {
            g_fxaa.store(parseBoolStr(fx, false), std::memory_order_relaxed);
        }
        if (const char *sb = std::getenv("BASARA_SHADE_BOOST"); sb && *sb)
        {
            g_shadeBoost.store(parseBoolStr(sb, false), std::memory_order_relaxed);
        }
        if (const char *br = std::getenv("BASARA_BRIGHTNESS"); br && *br)
        {
            g_brightness.store(std::clamp(std::atoi(br), 0, 100), std::memory_order_relaxed);
        }
        if (const char *ct = std::getenv("BASARA_CONTRAST"); ct && *ct)
        {
            g_contrast.store(std::clamp(std::atoi(ct), 0, 100), std::memory_order_relaxed);
        }
        if (const char *st = std::getenv("BASARA_SATURATION"); st && *st)
        {
            g_saturation.store(std::clamp(std::atoi(st), 0, 100), std::memory_order_relaxed);
        }
        if (const char *gm = std::getenv("BASARA_GAMMA"); gm && *gm)
        {
            g_gamma.store(std::clamp(std::atoi(gm), 10, 100), std::memory_order_relaxed);
        }
        if (const char *pm = std::getenv("BASARA_PAUSE_ON_MENU"); pm && *pm)
        {
            g_pauseOnMenu.store(parseBoolStr(pm, true), std::memory_order_relaxed);
        }
        if (const char *s = std::getenv("PS2X_GS_HW_SCALE"); s && *s)
        {
            g_upscale.store(std::clamp(static_cast<float>(std::atof(s)), 0.5f, 8.0f), std::memory_order_relaxed);
        }
        else if (const char *bs = std::getenv("BASARA_GS_UPSCALE"); bs && *bs)
        {
            g_upscale.store(std::clamp(static_cast<float>(std::atof(bs)), 0.5f, 8.0f), std::memory_order_relaxed);
        }
        if (const char *v = std::getenv("BASARA_VSYNC"); v && *v)
        {
            g_vsync.store(parseBoolStr(v, true), std::memory_order_relaxed);
        }
        if (const char *fs = std::getenv("BASARA_FULLSCREEN"); fs && *fs)
        {
            g_fullscreen.store(parseBoolStr(fs, true), std::memory_order_relaxed);
        }
        else if (basara::recomp_launcher::isBigPictureMode())
        {
            g_fullscreen.store(true, std::memory_order_relaxed);
        }
        if (const char *vol = std::getenv("BASARA_VOLUME"); vol && *vol)
        {
            g_masterVolume.store(std::clamp(static_cast<float>(std::atof(vol)), 0.0f, 1.0f), std::memory_order_relaxed);
        }
        if (const char *bgm = std::getenv("BASARA_BGM_VOLUME"); bgm && *bgm)
        {
            g_bgmVolume.store(std::clamp(static_cast<float>(std::atof(bgm)), 0.0f, 1.0f), std::memory_order_relaxed);
        }
        if (const char *sfx = std::getenv("BASARA_SFX_VOLUME"); sfx && *sfx)
        {
            g_sfxVolume.store(std::clamp(static_cast<float>(std::atof(sfx)), 0.0f, 1.0f), std::memory_order_relaxed);
        }
        if (const char *rm = std::getenv("BASARA_RUMBLE"); rm && *rm)
        {
            g_rumble.store(parseBoolStr(rm, true), std::memory_order_relaxed);
        }
        if (const char *p2 = std::getenv("BASARA_P2_FIRST_GAMEPAD"); p2 && *p2)
        {
            g_p2FirstGamepad.store(parseBoolStr(p2, false), std::memory_order_relaxed);
        }
        if (const char *dz = std::getenv("BASARA_STICK_DEADZONE"); dz && *dz)
        {
            g_stickDeadzone.store(std::clamp(static_cast<float>(std::atof(dz)), 0.0f, 0.40f), std::memory_order_relaxed);
        }
        if (const char *sc = std::getenv("BASARA_STICK_SCALE"); sc && *sc)
        {
            g_stickScale.store(std::clamp(static_cast<float>(std::atof(sc)), 0.50f, 2.00f), std::memory_order_relaxed);
        }
        if (const char *ab = std::getenv("BASARA_AUTO_BUG_CAPTURE"); ab && *ab)
        {
            g_autoBugCapture.store(parseBoolStr(ab, false), std::memory_order_relaxed);
        }
        if (const char *pe = std::getenv("BASARA_PINE"); pe && *pe)
        {
            g_pineEnabled.store(parseBoolStr(pe, false), std::memory_order_relaxed);
        }
        if (const char *ps = std::getenv("BASARA_PINE_SLOT"); ps && *ps)
        {
            const int slot = std::clamp(std::atoi(ps), 1024, 65535);
            g_pineSlot.store(slot, std::memory_order_relaxed);
        }
        if (const char *dt = std::getenv("BASARA_DUMP_TEXTURES"); dt && *dt)
        {
            g_dumpTextures.store(parseBoolStr(dt, false), std::memory_order_relaxed);
        }
        if (const char *rt = std::getenv("BASARA_REPLACE_TEXTURES"); rt && *rt)
        {
            g_loadReplacementTextures.store(parseBoolStr(rt, false), std::memory_order_relaxed);
        }
        if (const char *pg = std::getenv("BASARA_PCSX2_GS"); pg && *pg)
        {
            const std::string lp = lowerCopy(pg);
            if (lp == "vulkan" || lp == "vk")
                g_pcsx2GsMode.store(1, std::memory_order_relaxed);
            else if (lp == "sw" || lp == "software")
                g_pcsx2GsMode.store(2, std::memory_order_relaxed);
            else
                g_pcsx2GsMode.store(std::clamp(std::atoi(pg), 0, 2), std::memory_order_relaxed);
        }
        if (const char *pb = std::getenv("BASARA_PCSX2_BLENDING"); pb && *pb)
            g_pcsx2Blending.store(std::clamp(std::atoi(pb), 0, 5), std::memory_order_relaxed);
        if (const char *pt = std::getenv("BASARA_PCSX2_TEX_PRELOAD"); pt && *pt)
            g_pcsx2TexPreload.store(std::clamp(std::atoi(pt), 0, 2), std::memory_order_relaxed);
        if (const char *pd = std::getenv("BASARA_PCSX2_DITHERING"); pd && *pd)
            g_pcsx2Dithering.store(std::clamp(std::atoi(pd), 0, 2), std::memory_order_relaxed);
        if (const char *pr = std::getenv("BASARA_PCSX2_ROUND_SPRITE"); pr && *pr)
            g_pcsx2RoundSprite.store(std::clamp(std::atoi(pr), 0, 2), std::memory_order_relaxed);
        if (const char *pa = std::getenv("BASARA_PCSX2_ALIGN_SPRITE"); pa && *pa)
            g_pcsx2AlignSprite.store(parseBoolStr(pa, false), std::memory_order_relaxed);
        if (const char *pm = std::getenv("BASARA_PCSX2_MERGE_PP_SPRITE"); pm && *pm)
            g_pcsx2MergePpSprite.store(parseBoolStr(pm, false), std::memory_order_relaxed);
        if (const char *pf = std::getenv("BASARA_PCSX2_TRILINEAR_FILTER"); pf && *pf)
            g_pcsx2TrilinearFilter.store(std::clamp(std::atoi(pf), -1, 2), std::memory_order_relaxed);
        if (const char *mc = std::getenv("BASARA_MOUSE_CAMERA"); mc && *mc)
            g_mouseCamera.store(parseBoolStr(mc, false), std::memory_order_relaxed);
        if (const char *ms = std::getenv("BASARA_MOUSE_SENSITIVITY"); ms && *ms)
            g_mouseSensitivity.store(std::clamp(static_cast<float>(std::atof(ms)), 0.10f, 3.00f), std::memory_order_relaxed);
        if (const char *mi = std::getenv("BASARA_MOUSE_INVERT_Y"); mi && *mi)
            g_mouseInvertY.store(parseBoolStr(mi, false), std::memory_order_relaxed);
        if (const char *me = std::getenv("BASARA_MODS"); me && *me)
            g_modsEnabled.store(parseBoolStr(me, true), std::memory_order_relaxed);
        if (const char *sl = std::getenv("BASARA_SUBTITLE_LANG"); sl && *sl)
        {
            const std::string lv = lowerCopy(sl);
            if (lv == "id" || lv == "1") g_subtitleLang.store(1, std::memory_order_relaxed);
            else if (lv == "en" || lv == "2") g_subtitleLang.store(2, std::memory_order_relaxed);
            else g_subtitleLang.store(0, std::memory_order_relaxed);
        }
        if (const char *la = std::getenv("BASARA_LOG_AUDIO_CLIPS"); la && *la)
            g_logAudioClips.store(parseBoolStr(la, false), std::memory_order_relaxed);
        if (const char *pp = std::getenv("BASARA_POST_PRESET"); pp && *pp)
            g_postPreset.store(std::clamp(std::atoi(pp), 0, 3), std::memory_order_relaxed);
        if (const char *dr = std::getenv("BASARA_DISCORD_RPC"); dr && *dr)
            g_discordRpc.store(parseBoolStr(dr, false), std::memory_order_relaxed);
        if (const char *pf = std::getenv("BASARA_PRESENT_FILTER"); pf && *pf)
        {
            const std::string lv = lowerCopy(pf);
            int m = 1;
            if (lv == "bilinear" || lv == "0") m = 0;
            else if (lv == "lanczos" || lv == "1") m = 1;
            else if (lv == "fsr" || lv == "fsr1" || lv == "2") m = 2;
            else m = std::clamp(std::atoi(pf), 0, 2);
            g_presentFilter.store(m, std::memory_order_relaxed);
        }
        if (const char *su = std::getenv("BASARA_SPRITE_UPSCALE"); su && *su)
        {
            const std::string lv = lowerCopy(su);
            int m = (lv == "super-xbr" || lv == "xbr" || lv == "on" || lv == "true" || lv == "1") ? 1
                  : ((lv == "off" || lv == "false" || lv == "0") ? 0 : std::clamp(std::atoi(su), 0, 1));
            g_spriteUpscale.store(m, std::memory_order_relaxed);
        }
        if (const char *mm = std::getenv("BASARA_MIPMAPS_3D"); mm && *mm)
            g_mipmaps3d.store(parseBoolStr(mm, true), std::memory_order_relaxed);
        if (const char *ao = std::getenv("BASARA_SSAO"); ao && *ao)
        {
            const std::string lv = lowerCopy(ao);
            int m = (lv == "off" || lv == "0") ? 0
                  : ((lv == "low" || lv == "1") ? 1
                  : ((lv == "high" || lv == "2") ? 2 : std::clamp(std::atoi(ao), 0, 2)));
            g_ssao.store(m, std::memory_order_relaxed);
        }
        if (const char *hb = std::getenv("BASARA_HDR_BLOOM"); hb && *hb)
            g_hdrBloom.store(parseBoolStr(hb, false), std::memory_order_relaxed);
        if (const char *tm = std::getenv("BASARA_TONEMAP"); tm && *tm)
        {
            const std::string lv = lowerCopy(tm);
            int m = (lv == "off" || lv == "0") ? 0
                  : ((lv == "aces" || lv == "1") ? 1
                  : ((lv == "filmic" || lv == "2") ? 2 : std::clamp(std::atoi(tm), 0, 2)));
            g_tonemap.store(m, std::memory_order_relaxed);
        }
        if (const char *dd = std::getenv("BASARA_DRAW_DISTANCE"); dd && *dd)
        {
            const std::string lv = lowerCopy(dd);
            int m = (lv == "default" || lv == "0") ? 0
                  : ((lv == "extended" || lv == "1") ? 1
                  : ((lv == "far" || lv == "2") ? 2 : std::clamp(std::atoi(dd), 0, 2)));
            g_drawDistance.store(m, std::memory_order_relaxed);
        }
        if (const char *mb = std::getenv("BASARA_DISABLE_MOTION_BLUR"); mb && *mb)
            g_disableMotionBlur.store(parseBoolStr(mb, false), std::memory_order_relaxed);
        if (const char *ul = std::getenv("BASARA_UI_LANG"); ul && *ul)
        {
            const std::string lv = lowerCopy(ul);
            if (lv == "en" || lv == "english" || lv == "2") g_uiLanguage.store(2, std::memory_order_relaxed);
            else if (lv == "id" || lv == "indonesia" || lv == "1") g_uiLanguage.store(1, std::memory_order_relaxed);
        }
        if (const char *tl = std::getenv("BASARA_TEXT_LANG"); tl && *tl)
        {
            const std::string lv = lowerCopy(tl);
            if (lv == "id" || lv == "indonesia" || lv == "1") g_textLanguage.store(1, std::memory_order_relaxed);
            else if (lv == "en" || lv == "english" || lv == "2") g_textLanguage.store(2, std::memory_order_relaxed);
            else if (lv == "jp" || lv == "ja" || lv == "0") g_textLanguage.store(0, std::memory_order_relaxed);
        }
        if (const char *lu = std::getenv("BASARA_LOG_UNTRANSLATED"); lu && *lu)
            g_logUntranslatedStrings.store(parseBoolStr(lu, false), std::memory_order_relaxed);
        if (const char *cf = std::getenv("BASARA_CAMERA_FOV"); cf && *cf)
            g_cameraFov.store(std::clamp(std::atoi(cf), 85, 135), std::memory_order_relaxed);
        if (const char *rs = std::getenv("BASARA_RUMBLE_STRENGTH"); rs && *rs)
            g_rumbleStrength.store(std::clamp(std::atoi(rs), 10, 100), std::memory_order_relaxed);
        if (const char *fb = std::getenv("BASARA_FMV_BLUR_SIDEBARS"); fb && *fb)
            g_fmvBlurSidebars.store(parseBoolStr(fb, true), std::memory_order_relaxed);
        if (const char *ff = std::getenv("BASARA_FAST_FORWARD"); ff && *ff)
            g_fastForward.store(parseBoolStr(ff, false), std::memory_order_relaxed);
        if (const char *ffs = std::getenv("BASARA_FAST_FORWARD_SPEED"); ffs && *ffs)
            g_fastForwardSpeed.store(std::clamp(std::atoi(ffs), 2, 4), std::memory_order_relaxed);
        if (const char *df = std::getenv("BASARA_DEPTH_FOG"); df && *df)
            g_depthFog.store(std::clamp(std::atoi(df), 0, 2), std::memory_order_relaxed);
        if (const char *rl = std::getenv("BASARA_RIM_LIGHT"); rl && *rl)
            g_rimLight.store(std::clamp(std::atoi(rl), 0, 2), std::memory_order_relaxed);
        if (const char *wc = std::getenv("BASARA_WATER_CONTACT_FX"); wc && *wc)
            g_waterContactFx.store(parseBoolStr(wc, false), std::memory_order_relaxed);
        if (const char *vb = std::getenv("BASARA_VFX_BLOOM_BOOST"); vb && *vb)
            g_vfxBloomBoost.store(parseBoolStr(vb, false), std::memory_order_relaxed);
        if (const char *zf = std::getenv("BASARA_FIX_Z_FIGHTING"); zf && *zf)
            g_fixZFighting.store(parseBoolStr(zf, false), std::memory_order_relaxed);
        if (const char *fp = std::getenv("BASARA_FRAME_PACING"); fp && *fp)
            g_framePacing.store(parseBoolStr(fp, true), std::memory_order_relaxed);
    }

    inline void init()
    {
        std::call_once(g_initOnce, []() {
            loadIniFile();
            applyEnvOverrides();
        });
    }

    inline uint64_t textureReloadSeq() { return g_textureReloadSeq.load(std::memory_order_relaxed); }
    inline void requestTextureReload() { g_textureReloadSeq.fetch_add(1u, std::memory_order_relaxed); }
    inline uint64_t modsReloadSeq() { return g_modsReloadSeq.load(std::memory_order_relaxed); }
    inline void requestModsReload()
    {
        g_modsReloadSeq.fetch_add(1u, std::memory_order_relaxed);
        g_textureReloadSeq.fetch_add(1u, std::memory_order_relaxed);
    }

    inline void resetDefaults()
    {
        g_aspectMode.store(0, std::memory_order_relaxed);
        g_trueWidescreen3d.store(true, std::memory_order_relaxed);
        g_keepHud43.store(true, std::memory_order_relaxed);
        g_halfPixelBloom.store(true, std::memory_order_relaxed);
        g_casSharpen.store(0.0f, std::memory_order_relaxed);
        g_anisotropy.store(0, std::memory_order_relaxed);
        g_fxaa.store(false, std::memory_order_relaxed);
        g_shadeBoost.store(false, std::memory_order_relaxed);
        g_brightness.store(50, std::memory_order_relaxed);
        g_contrast.store(50, std::memory_order_relaxed);
        g_saturation.store(50, std::memory_order_relaxed);
        g_gamma.store(50, std::memory_order_relaxed);
        g_pauseOnMenu.store(true, std::memory_order_relaxed);
        g_upscale.store(2.0f, std::memory_order_relaxed);
        g_vsync.store(true, std::memory_order_relaxed);
        g_fullscreen.store(true, std::memory_order_relaxed);
        g_masterVolume.store(1.0f, std::memory_order_relaxed);
        g_bgmVolume.store(1.0f, std::memory_order_relaxed);
        g_sfxVolume.store(1.0f, std::memory_order_relaxed);
        g_pcsx2Blending.store(1, std::memory_order_relaxed);
        g_pcsx2TexPreload.store(2, std::memory_order_relaxed);
        g_pcsx2Dithering.store(2, std::memory_order_relaxed);
        g_pcsx2RoundSprite.store(0, std::memory_order_relaxed);
        g_pcsx2AlignSprite.store(false, std::memory_order_relaxed);
        g_pcsx2MergePpSprite.store(false, std::memory_order_relaxed);
        g_pcsx2TrilinearFilter.store(-1, std::memory_order_relaxed);
        g_rumble.store(true, std::memory_order_relaxed);
        g_p2FirstGamepad.store(false, std::memory_order_relaxed);
        g_stickDeadzone.store(0.08f, std::memory_order_relaxed);
        g_stickScale.store(1.0f, std::memory_order_relaxed);
        g_autoBugCapture.store(false, std::memory_order_relaxed);
        g_pineEnabled.store(false, std::memory_order_relaxed);
        g_pineSlot.store(28011, std::memory_order_relaxed);
        g_dumpTextures.store(false, std::memory_order_relaxed);
        g_loadReplacementTextures.store(false, std::memory_order_relaxed);
        g_mouseCamera.store(false, std::memory_order_relaxed);
        g_mouseSensitivity.store(1.0f, std::memory_order_relaxed);
        g_mouseInvertY.store(false, std::memory_order_relaxed);
        g_modsEnabled.store(true, std::memory_order_relaxed);
        g_subtitleLang.store(1, std::memory_order_relaxed);
        g_logAudioClips.store(false, std::memory_order_relaxed);
        g_postPreset.store(0, std::memory_order_relaxed);
        g_discordRpc.store(false, std::memory_order_relaxed);
        g_presentFilter.store(1, std::memory_order_relaxed);
        g_spriteUpscale.store(0, std::memory_order_relaxed);
        g_mipmaps3d.store(true, std::memory_order_relaxed);
        g_ssao.store(0, std::memory_order_relaxed);
        g_hdrBloom.store(false, std::memory_order_relaxed);
        g_tonemap.store(0, std::memory_order_relaxed);
        g_drawDistance.store(0, std::memory_order_relaxed);
        g_disableMotionBlur.store(false, std::memory_order_relaxed);
        g_uiLanguage.store(1, std::memory_order_relaxed);
        g_textLanguage.store(1, std::memory_order_relaxed);
        g_logUntranslatedStrings.store(false, std::memory_order_relaxed);
        g_cameraFov.store(100, std::memory_order_relaxed);
        g_rumbleStrength.store(100, std::memory_order_relaxed);
        g_fmvBlurSidebars.store(true, std::memory_order_relaxed);
        g_fastForward.store(false, std::memory_order_relaxed);
        g_fastForwardSpeed.store(2, std::memory_order_relaxed);
        g_fastForwardHeld.store(false, std::memory_order_relaxed);
        g_depthFog.store(0, std::memory_order_relaxed);
        g_rimLight.store(0, std::memory_order_relaxed);
        g_waterContactFx.store(false, std::memory_order_relaxed);
        g_vfxBloomBoost.store(false, std::memory_order_relaxed);
        g_fixZFighting.store(false, std::memory_order_relaxed);
        g_framePacing.store(true, std::memory_order_relaxed);
        requestModsReload();
    }

    inline int aspectMode() { init(); return g_aspectMode.load(std::memory_order_relaxed); }
    inline void setAspectMode(int m) { init(); g_aspectMode.store(std::clamp(m, 0, 3), std::memory_order_relaxed); }
    inline bool trueWidescreen3d() { init(); return g_trueWidescreen3d.load(std::memory_order_relaxed); }
    inline void setTrueWidescreen3d(bool v) { init(); g_trueWidescreen3d.store(v, std::memory_order_relaxed); }
    inline bool keepHud43() { init(); return g_keepHud43.load(std::memory_order_relaxed); }
    inline void setKeepHud43(bool v) { init(); g_keepHud43.store(v, std::memory_order_relaxed); }
    inline bool halfPixelBloom() { init(); return g_halfPixelBloom.load(std::memory_order_relaxed); }
    inline void setHalfPixelBloom(bool v) { init(); g_halfPixelBloom.store(v, std::memory_order_relaxed); }
    inline float casSharpen() { init(); return g_casSharpen.load(std::memory_order_relaxed); }
    inline void setCasSharpen(float v) { init(); g_casSharpen.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed); }
    inline int anisotropy() { init(); return g_anisotropy.load(std::memory_order_relaxed); }
    inline void setAnisotropy(int a)
    {
        init();
        const int snapped = (a <= 1) ? 0 : (a < 4 ? 2 : (a < 8 ? 4 : (a < 16 ? 8 : 16)));
        g_anisotropy.store(snapped, std::memory_order_relaxed);
    }
    inline bool fxaa() { init(); return g_fxaa.load(std::memory_order_relaxed); }
    inline void setFxaa(bool v) { init(); g_fxaa.store(v, std::memory_order_relaxed); }
    inline bool shadeBoost() { init(); return g_shadeBoost.load(std::memory_order_relaxed); }
    inline void setShadeBoost(bool v) { init(); g_shadeBoost.store(v, std::memory_order_relaxed); }
    inline int brightness() { init(); return g_brightness.load(std::memory_order_relaxed); }
    inline void setBrightness(int v) { init(); g_brightness.store(std::clamp(v, 0, 100), std::memory_order_relaxed); }
    inline int contrast() { init(); return g_contrast.load(std::memory_order_relaxed); }
    inline void setContrast(int v) { init(); g_contrast.store(std::clamp(v, 0, 100), std::memory_order_relaxed); }
    inline int saturation() { init(); return g_saturation.load(std::memory_order_relaxed); }
    inline void setSaturation(int v) { init(); g_saturation.store(std::clamp(v, 0, 100), std::memory_order_relaxed); }
    inline int gamma() { init(); return g_gamma.load(std::memory_order_relaxed); }
    inline void setGamma(int v) { init(); g_gamma.store(std::clamp(v, 10, 100), std::memory_order_relaxed); }
    inline bool pauseOnMenu() { init(); return g_pauseOnMenu.load(std::memory_order_relaxed); }
    inline void setPauseOnMenu(bool v) { init(); g_pauseOnMenu.store(v, std::memory_order_relaxed); }
    inline bool isGamePaused() { return pauseOnMenu() && g_uiOverlayVisible.load(std::memory_order_relaxed); }
    inline float upscale() { init(); return g_upscale.load(std::memory_order_relaxed); }
    inline void setUpscale(float s) { init(); g_upscale.store(std::clamp(s, 0.5f, 8.0f), std::memory_order_relaxed); }
    inline bool vsync() { init(); return g_vsync.load(std::memory_order_relaxed); }
    inline void setVsync(bool v) { init(); g_vsync.store(v, std::memory_order_relaxed); }
    inline bool fullscreen() { init(); return g_fullscreen.load(std::memory_order_relaxed); }
    inline void setFullscreen(bool v) { init(); g_fullscreen.store(v, std::memory_order_relaxed); }
    inline float masterVolume() { init(); return g_masterVolume.load(std::memory_order_relaxed); }
    inline void setMasterVolume(float v) { init(); g_masterVolume.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed); }
    inline float bgmVolume() { init(); return g_bgmVolume.load(std::memory_order_relaxed); }
    inline void setBgmVolume(float v) { init(); g_bgmVolume.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed); }
    inline float sfxVolume() { init(); return g_sfxVolume.load(std::memory_order_relaxed); }
    inline void setSfxVolume(float v) { init(); g_sfxVolume.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed); }
    inline bool rumble() { init(); return g_rumble.load(std::memory_order_relaxed); }
    inline void setRumble(bool v) { init(); g_rumble.store(v, std::memory_order_relaxed); }
    inline bool p2FirstGamepad() { init(); return g_p2FirstGamepad.load(std::memory_order_relaxed); }
    inline void setP2FirstGamepad(bool v) { init(); g_p2FirstGamepad.store(v, std::memory_order_relaxed); }
    inline float stickDeadzone() { init(); return g_stickDeadzone.load(std::memory_order_relaxed); }
    inline void setStickDeadzone(float dz) { init(); g_stickDeadzone.store(std::clamp(dz, 0.0f, 0.40f), std::memory_order_relaxed); }
    inline float stickScale() { init(); return g_stickScale.load(std::memory_order_relaxed); }
    inline void setStickScale(float sc) { init(); g_stickScale.store(std::clamp(sc, 0.50f, 2.00f), std::memory_order_relaxed); }
    inline bool autoBugCapture() { init(); return g_autoBugCapture.load(std::memory_order_relaxed); }
    inline void setAutoBugCapture(bool v) { init(); g_autoBugCapture.store(v, std::memory_order_relaxed); }
    inline bool pineEnabled() { init(); return g_pineEnabled.load(std::memory_order_relaxed); }
    inline void setPineEnabled(bool v) { init(); g_pineEnabled.store(v, std::memory_order_relaxed); }
    inline int pineSlot() { init(); return g_pineSlot.load(std::memory_order_relaxed); }
    inline void setPineSlot(int s) { init(); g_pineSlot.store(std::clamp(s, 1024, 65535), std::memory_order_relaxed); }
    inline bool dumpTextures() { init(); return g_dumpTextures.load(std::memory_order_relaxed); }
    inline void setDumpTextures(bool v) { init(); g_dumpTextures.store(v, std::memory_order_relaxed); }
    inline bool loadReplacementTextures() { init(); return g_loadReplacementTextures.load(std::memory_order_relaxed); }
    inline void setLoadReplacementTextures(bool v) { init(); g_loadReplacementTextures.store(v, std::memory_order_relaxed); }
    inline int pcsx2GsMode() { init(); return g_pcsx2GsMode.load(std::memory_order_relaxed); }
    inline void setPcsx2GsMode(int m) { init(); g_pcsx2GsMode.store(std::clamp(m, 0, 2), std::memory_order_relaxed); }
    inline int pcsx2Blending() { init(); return g_pcsx2Blending.load(std::memory_order_relaxed); }
    inline void setPcsx2Blending(int v) { init(); g_pcsx2Blending.store(std::clamp(v, 0, 5), std::memory_order_relaxed); }
    inline int pcsx2TexPreload() { init(); return g_pcsx2TexPreload.load(std::memory_order_relaxed); }
    inline void setPcsx2TexPreload(int v) { init(); g_pcsx2TexPreload.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline int pcsx2Dithering() { init(); return g_pcsx2Dithering.load(std::memory_order_relaxed); }
    inline void setPcsx2Dithering(int v) { init(); g_pcsx2Dithering.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline int pcsx2RoundSprite() { init(); return g_pcsx2RoundSprite.load(std::memory_order_relaxed); }
    inline void setPcsx2RoundSprite(int v) { init(); g_pcsx2RoundSprite.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline bool pcsx2AlignSprite() { init(); return g_pcsx2AlignSprite.load(std::memory_order_relaxed); }
    inline void setPcsx2AlignSprite(bool v) { init(); g_pcsx2AlignSprite.store(v, std::memory_order_relaxed); }
    inline bool pcsx2MergePpSprite() { init(); return g_pcsx2MergePpSprite.load(std::memory_order_relaxed); }
    inline void setPcsx2MergePpSprite(bool v) { init(); g_pcsx2MergePpSprite.store(v, std::memory_order_relaxed); }
    inline int pcsx2TrilinearFilter() { init(); return g_pcsx2TrilinearFilter.load(std::memory_order_relaxed); }
    inline void setPcsx2TrilinearFilter(int v) { init(); g_pcsx2TrilinearFilter.store(std::clamp(v, -1, 2), std::memory_order_relaxed); }
    inline bool mouseCamera() { init(); return g_mouseCamera.load(std::memory_order_relaxed); }
    inline void setMouseCamera(bool v) { init(); g_mouseCamera.store(v, std::memory_order_relaxed); }
    inline float mouseSensitivity() { init(); return g_mouseSensitivity.load(std::memory_order_relaxed); }
    inline void setMouseSensitivity(float v) { init(); g_mouseSensitivity.store(std::clamp(v, 0.10f, 3.00f), std::memory_order_relaxed); }
    inline bool mouseInvertY() { init(); return g_mouseInvertY.load(std::memory_order_relaxed); }
    inline void setMouseInvertY(bool v) { init(); g_mouseInvertY.store(v, std::memory_order_relaxed); }
    inline bool modsEnabled() { init(); return g_modsEnabled.load(std::memory_order_relaxed); }
    inline void setModsEnabled(bool v)
    {
        init();
        if (g_modsEnabled.exchange(v, std::memory_order_relaxed) != v)
            requestModsReload();
    }
    inline int subtitleLang() { init(); return g_subtitleLang.load(std::memory_order_relaxed); }
    inline void setSubtitleLang(int v) { init(); g_subtitleLang.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline bool logAudioClips() { init(); return g_logAudioClips.load(std::memory_order_relaxed); }
    inline void setLogAudioClips(bool v) { init(); g_logAudioClips.store(v, std::memory_order_relaxed); }
    inline int postPreset() { init(); return g_postPreset.load(std::memory_order_relaxed); }
    inline void setPostPreset(int v) { init(); g_postPreset.store(std::clamp(v, 0, 3), std::memory_order_relaxed); }
    inline bool discordRpc() { init(); return g_discordRpc.load(std::memory_order_relaxed); }
    inline void setDiscordRpc(bool v) { init(); g_discordRpc.store(v, std::memory_order_relaxed); }
    inline int presentFilter() { init(); return g_presentFilter.load(std::memory_order_relaxed); }
    inline void setPresentFilter(int v) { init(); g_presentFilter.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline int spriteUpscale() { init(); return g_spriteUpscale.load(std::memory_order_relaxed); }
    inline void setSpriteUpscale(int v) { init(); g_spriteUpscale.store(std::clamp(v, 0, 1), std::memory_order_relaxed); }
    inline bool mipmaps3d() { init(); return g_mipmaps3d.load(std::memory_order_relaxed); }
    inline void setMipmaps3d(bool v) { init(); g_mipmaps3d.store(v, std::memory_order_relaxed); }
    inline int ssao() { init(); return g_ssao.load(std::memory_order_relaxed); }
    inline void setSsao(int v) { init(); g_ssao.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline bool hdrBloom() { init(); return g_hdrBloom.load(std::memory_order_relaxed); }
    inline void setHdrBloom(bool v) { init(); g_hdrBloom.store(v, std::memory_order_relaxed); }
    inline int tonemap() { init(); return g_tonemap.load(std::memory_order_relaxed); }
    inline void setTonemap(int v) { init(); g_tonemap.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline int drawDistance() { init(); return g_drawDistance.load(std::memory_order_relaxed); }
    inline void setDrawDistance(int v) { init(); g_drawDistance.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline float drawDistanceScale()
    {
        const int m = drawDistance();
        return (m == 2) ? 1.5f : ((m == 1) ? 1.25f : 1.0f);
    }
    inline bool disableMotionBlur() { init(); return g_disableMotionBlur.load(std::memory_order_relaxed); }
    inline void setDisableMotionBlur(bool v) { init(); g_disableMotionBlur.store(v, std::memory_order_relaxed); }
    inline int uiLanguage() { init(); return g_uiLanguage.load(std::memory_order_relaxed); }
    inline void setUiLanguage(int v)
    {
        init();
        const int nv = (v == 2) ? 2 : 1;
        if (g_uiLanguage.exchange(nv, std::memory_order_relaxed) != nv)
            requestModsReload();
    }
    inline const char *uiLanguageCode() { return uiLanguage() == 2 ? "en" : "id"; }
    inline bool uiIndonesian() { return uiLanguage() == 1; }
    inline int textLanguage() { init(); return g_textLanguage.load(std::memory_order_relaxed); }
    inline void setTextLanguage(int v)
    {
        init();
        const int nv = std::clamp(v, 0, 2);
        if (g_textLanguage.exchange(nv, std::memory_order_relaxed) != nv)
            requestModsReload();
    }
    inline const char *textLanguageCode()
    {
        const int tl = textLanguage();
        return (tl == 1) ? "id" : ((tl == 2) ? "en" : "jp");
    }
    inline bool logUntranslatedStrings() { init(); return g_logUntranslatedStrings.load(std::memory_order_relaxed); }
    inline void setLogUntranslatedStrings(bool v) { init(); g_logUntranslatedStrings.store(v, std::memory_order_relaxed); }
    inline int cameraFov() { init(); return g_cameraFov.load(std::memory_order_relaxed); }
    inline void setCameraFov(int v) { init(); g_cameraFov.store(std::clamp(v, 85, 135), std::memory_order_relaxed); }
    inline float cameraFovScale()
    {
        const int fov = cameraFov();
        return (fov == 100) ? 1.0f : (100.0f / static_cast<float>(fov));
    }
    inline int rumbleStrength() { init(); return g_rumbleStrength.load(std::memory_order_relaxed); }
    inline void setRumbleStrength(int v) { init(); g_rumbleStrength.store(std::clamp(v, 10, 100), std::memory_order_relaxed); }
    inline bool fmvBlurSidebars() { init(); return g_fmvBlurSidebars.load(std::memory_order_relaxed); }
    inline void setFmvBlurSidebars(bool v) { init(); g_fmvBlurSidebars.store(v, std::memory_order_relaxed); }
    inline bool fastForward() { init(); return g_fastForward.load(std::memory_order_relaxed); }
    inline void setFastForward(bool v) { init(); g_fastForward.store(v, std::memory_order_relaxed); }
    inline int fastForwardSpeed() { init(); return g_fastForwardSpeed.load(std::memory_order_relaxed); }
    inline void setFastForwardSpeed(int v) { init(); g_fastForwardSpeed.store(std::clamp(v, 2, 4), std::memory_order_relaxed); }
    inline void setFastForwardHeld(bool v) { g_fastForwardHeld.store(v, std::memory_order_relaxed); }
    inline bool isFastForwardActive()
    {
        return fastForward() || g_fastForwardHeld.load(std::memory_order_relaxed);
    }
    inline int activeFastForwardScale()
    {
        return isFastForwardActive() ? fastForwardSpeed() : 1;
    }
    inline int depthFog() { init(); return g_depthFog.load(std::memory_order_relaxed); }
    inline void setDepthFog(int v) { init(); g_depthFog.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline int rimLight() { init(); return g_rimLight.load(std::memory_order_relaxed); }
    inline void setRimLight(int v) { init(); g_rimLight.store(std::clamp(v, 0, 2), std::memory_order_relaxed); }
    inline bool waterContactFx() { init(); return g_waterContactFx.load(std::memory_order_relaxed); }
    inline void setWaterContactFx(bool v) { init(); g_waterContactFx.store(v, std::memory_order_relaxed); }
    inline bool vfxBloomBoost() { init(); return g_vfxBloomBoost.load(std::memory_order_relaxed); }
    inline void setVfxBloomBoost(bool v) { init(); g_vfxBloomBoost.store(v, std::memory_order_relaxed); }
    inline bool fixZFighting() { init(); return g_fixZFighting.load(std::memory_order_relaxed); }
    inline void setFixZFighting(bool v) { init(); g_fixZFighting.store(v, std::memory_order_relaxed); }
    inline bool framePacing() { init(); return g_framePacing.load(std::memory_order_relaxed); }
    inline void setFramePacing(bool v) { init(); g_framePacing.store(v, std::memory_order_relaxed); }
    inline void setLiveBattleStage(bool inBattle, uint32_t stageId)
    {
        g_inBattleState.store(inBattle, std::memory_order_relaxed);
        g_currentStageId.store(stageId, std::memory_order_relaxed);
    }
    inline bool liveInBattle() { return g_inBattleState.load(std::memory_order_relaxed); }
    inline uint32_t liveStageId() { return g_currentStageId.load(std::memory_order_relaxed); }
    inline bool uiOverlayVisible() { return g_uiOverlayVisible.load(std::memory_order_relaxed); }
    inline void setUiOverlayVisible(bool v) { g_uiOverlayVisible.store(v, std::memory_order_relaxed); }

    inline bool isTrueWidescreen3dActive()
    {
        init();
        const int mode = g_aspectMode.load(std::memory_order_relaxed);
        return (mode == 1 || mode == 3) && g_trueWidescreen3d.load(std::memory_order_relaxed);
    }

    inline float widescreenHorizontalScale()
    {
        if (!isTrueWidescreen3dActive())
            return 1.0f;
        const int mode = g_aspectMode.load(std::memory_order_relaxed);
        return (mode == 3) ? (4.0f / 7.0f) : 0.75f;
    }

    inline bool isHud43Active()
    {
        return isTrueWidescreen3dActive() &&
               g_keepHud43.load(std::memory_order_relaxed) &&
               g_active3dScene.load(std::memory_order_relaxed);
    }

    inline void note3dMatrixCall()
    {
        g_3dMatrixCalls.fetch_add(1u, std::memory_order_relaxed);
    }

    inline void requestFullscreenToggle()
    {
        g_fullscreenToggleReq.store(true, std::memory_order_relaxed);
    }

    inline bool consumeFullscreenToggleRequest()
    {
        return g_fullscreenToggleReq.exchange(false, std::memory_order_relaxed);
    }
}
