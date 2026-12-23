#pragma once

#include "runtime/recomp_launcher.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>

namespace basara::controls
{
    enum ActionId : int
    {
        Up = 0,
        Down,
        Left,
        Right,
        Cross,
        Circle,
        Square,
        Triangle,
        L1,
        R1,
        L2,
        R2,
        Start,
        Select,
        L3,
        R3,
        LS_Up,
        LS_Down,
        LS_Left,
        LS_Right,
        RS_Up,
        RS_Down,
        RS_Left,
        RS_Right,
        kActionCount
    };

    inline constexpr int kButtonActionCount = 16;

    struct ActionMeta
    {
        ActionId id;
        const char *iniKey;
        const char *label;
        uint16_t padMask;
        bool isButton;
    };

    inline constexpr ActionMeta kActionMeta[kActionCount] = {
        {Up, "up", "D-Pad Up", 0x0010u, true},
        {Down, "down", "D-Pad Down", 0x0040u, true},
        {Left, "left", "D-Pad Left", 0x0080u, true},
        {Right, "right", "D-Pad Right", 0x0020u, true},
        {Cross, "cross", "Cross (Jump / Confirm)", 0x4000u, true},
        {Circle, "circle", "Circle (Basara Art / Cancel)", 0x2000u, true},
        {Square, "square", "Square (Normal Attack)", 0x8000u, true},
        {Triangle, "triangle", "Triangle (Special Art)", 0x1000u, true},
        {L1, "l1", "L1 (Guard / Center Camera)", 0x0400u, true},
        {R1, "r1", "R1 (Unique Skill / Dash)", 0x0800u, true},
        {L2, "l2", "L2 (Sengoku Drive)", 0x0100u, true},
        {R2, "r2", "R2 (Evade / Taunt)", 0x0200u, true},
        {Start, "start", "Start (Pause)", 0x0008u, true},
        {Select, "select", "Select (Map)", 0x0001u, true},
        {L3, "l3", "L3 (Left Stick Click)", 0x0002u, true},
        {R3, "r3", "R3 (Right Stick Click)", 0x0004u, true},
        {LS_Up, "ls_up", "Left Stick Up (Move)", 0u, false},
        {LS_Down, "ls_down", "Left Stick Down (Move)", 0u, false},
        {LS_Left, "ls_left", "Left Stick Left (Move)", 0u, false},
        {LS_Right, "ls_right", "Left Stick Right (Move)", 0u, false},
        {RS_Up, "rs_up", "Right Stick Up (Camera)", 0u, false},
        {RS_Down, "rs_down", "Right Stick Down (Camera)", 0u, false},
        {RS_Left, "rs_left", "Right Stick Left (Camera)", 0u, false},
        {RS_Right, "rs_right", "Right Stick Right (Camera)", 0u, false},
    };

    struct ActionBinding
    {
        int keyPrimary = 0;
        int keySecondary = 0;
        int padButton = 0;
    };

    struct ControlConfig
    {
        std::array<ActionBinding, kActionCount> bindings{};
        bool holdMashEnabled = false;
        uint16_t holdMashMask = 0u;
        int holdMashHz = 15;
        int holdMashDelayMs = 150;
    };

    inline constexpr std::array<ActionBinding, kActionCount> kDefaultBindings = {{
        {265, 87, 1},   // Up: KEY_UP, KEY_W, LEFT_FACE_UP
        {264, 83, 3},   // Down: KEY_DOWN, KEY_S, LEFT_FACE_DOWN
        {263, 65, 4},   // Left: KEY_LEFT, KEY_A, LEFT_FACE_LEFT
        {262, 68, 2},   // Right: KEY_RIGHT, KEY_D, LEFT_FACE_RIGHT
        {88, 32, 7},    // Cross: KEY_X, KEY_SPACE, RIGHT_FACE_DOWN
        {67, 256, 6},   // Circle: KEY_C, KEY_ESCAPE, RIGHT_FACE_RIGHT
        {90, 320, 8},   // Square: KEY_Z, KEY_KP_0, RIGHT_FACE_LEFT
        {86, 321, 5},   // Triangle: KEY_V, KEY_KP_1, RIGHT_FACE_UP
        {81, 0, 9},     // L1: KEY_Q, -, LEFT_TRIGGER_1
        {69, 0, 11},    // R1: KEY_E, -, RIGHT_TRIGGER_1
        {340, 0, 10},   // L2: KEY_LEFT_SHIFT, -, LEFT_TRIGGER_2
        {344, 0, 12},   // R2: KEY_RIGHT_SHIFT, -, RIGHT_TRIGGER_2
        {257, 0, 15},   // Start: KEY_ENTER, -, MIDDLE_RIGHT
        {258, 0, 13},   // Select: KEY_TAB, -, MIDDLE_LEFT
        {0, 0, 16},     // L3: -, -, LEFT_THUMB
        {0, 0, 17},     // R3: -, -, RIGHT_THUMB
        {87, 0, 0},     // LS_Up: KEY_W
        {83, 0, 0},     // LS_Down: KEY_S
        {65, 0, 0},     // LS_Left: KEY_A
        {68, 0, 0},     // LS_Right: KEY_D
        {73, 0, 0},     // RS_Up: KEY_I
        {75, 0, 0},     // RS_Down: KEY_K
        {74, 0, 0},     // RS_Left: KEY_J
        {76, 0, 0},     // RS_Right: KEY_L
    }};

    inline std::mutex &ctrlMutex()
    {
        static std::mutex m;
        return m;
    }

    inline ControlConfig &ctrlState()
    {
        static ControlConfig s{kDefaultBindings, false, 0u, 15, 150};
        return s;
    }

    inline std::once_flag &ctrlInitOnce()
    {
        static std::once_flag once;
        return once;
    }

    inline std::string controlsPath()
    {
        if (const char *custom = std::getenv("BASARA_CONTROLS_PATH"); custom && *custom)
            return std::string(custom);
        return basara::recomp_launcher::dataPath("controls.ini").string();
    }

    inline std::string trimStr(const std::string &s)
    {
        size_t b = 0;
        while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b])))
            ++b;
        size_t e = s.size();
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
            --e;
        return s.substr(b, e - b);
    }

    inline std::string lowerStr(std::string s)
    {
        for (char &ch : s)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    }

    inline constexpr int kMouseLeft = -1;
    inline constexpr int kMouseRight = -2;
    inline constexpr int kMouseMiddle = -3;
    inline constexpr int kMouseSide1 = -4;
    inline constexpr int kMouseSide2 = -5;
    inline constexpr int kWheelUp = -6;
    inline constexpr int kWheelDown = -7;

    inline std::string keyName(int key)
    {
        switch (key)
        {
        case kMouseLeft: return "Mouse1";
        case kMouseRight: return "Mouse2";
        case kMouseMiddle: return "Mouse3";
        case kMouseSide1: return "Mouse4";
        case kMouseSide2: return "Mouse5";
        case kWheelUp: return "WheelUp";
        case kWheelDown: return "WheelDown";
        default: break;
        }
        if (key <= 0)
            return "---";
        if (key >= 65 && key <= 90)
            return std::string(1, static_cast<char>(key));
        if (key >= 48 && key <= 57)
            return std::string(1, static_cast<char>(key));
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
        case 290: return "F1";
        case 291: return "F2";
        case 292: return "F3";
        case 293: return "F4";
        case 294: return "F5";
        case 295: return "F6";
        case 296: return "F7";
        case 297: return "F8";
        case 298: return "F9";
        case 299: return "F10";
        case 300: return "F11";
        case 301: return "F12";
        case 320: return "KP0";
        case 321: return "KP1";
        case 322: return "KP2";
        case 323: return "KP3";
        case 324: return "KP4";
        case 325: return "KP5";
        case 326: return "KP6";
        case 327: return "KP7";
        case 328: return "KP8";
        case 329: return "KP9";
        case 330: return "KP.";
        case 331: return "KP/";
        case 332: return "KP*";
        case 333: return "KP-";
        case 334: return "KP+";
        case 335: return "KPEnter";
        case 340: return "LShift";
        case 341: return "LCtrl";
        case 342: return "LAlt";
        case 344: return "RShift";
        case 345: return "RCtrl";
        case 346: return "RAlt";
        default: return "Key#" + std::to_string(key);
        }
    }

    inline std::string padButtonName(int btn)
    {
        switch (btn)
        {
        case 0: return "---";
        case 1: return "D-Up";
        case 2: return "D-Right";
        case 3: return "D-Down";
        case 4: return "D-Left";
        case 5: return "Triangle / Y";
        case 6: return "Circle / B";
        case 7: return "Cross / A";
        case 8: return "Square / X";
        case 9: return "L1 / LB";
        case 10: return "L2 / LT";
        case 11: return "R1 / RB";
        case 12: return "R2 / RT";
        case 13: return "Select / Back";
        case 14: return "Guide";
        case 15: return "Start";
        case 16: return "L3 / LS";
        case 17: return "R3 / RS";
        default: return "Pad#" + std::to_string(btn);
        }
    }

    inline bool loadControlsIniLocked(ControlConfig &cfg, std::string *outStatus = nullptr)
    {
        const std::string path = controlsPath();
        std::ifstream in(path);
        if (!in.is_open())
        {
            if (outStatus)
                *outStatus = "Using defaults (no " + path + " yet)";
            return false;
        }
        std::string line;
        while (std::getline(in, line))
        {
            const size_t hash = line.find_first_of("#;");
            if (hash != std::string::npos)
                line = line.substr(0, hash);
            line = trimStr(line);
            if (line.empty() || line.front() == '[')
                continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string k = lowerStr(trimStr(line.substr(0, eq)));
            const std::string v = trimStr(line.substr(eq + 1));

            if (k == "hold_mash_enabled")
            {
                const std::string lv = lowerStr(v);
                cfg.holdMashEnabled = (lv == "1" || lv == "true" || lv == "on" || lv == "yes");
                continue;
            }
            if (k == "hold_mash_mask")
            {
                cfg.holdMashMask = static_cast<uint16_t>(std::strtoul(v.c_str(), nullptr, 0));
                continue;
            }
            if (k == "hold_mash_hz")
            {
                cfg.holdMashHz = std::clamp(std::atoi(v.c_str()), 8, 20);
                continue;
            }
            if (k == "hold_mash_delay_ms")
            {
                cfg.holdMashDelayMs = std::clamp(std::atoi(v.c_str()), 50, 400);
                continue;
            }
            for (int i = 0; i < kActionCount; ++i)
            {
                if (k == kActionMeta[i].iniKey)
                {
                    int a = 0, b = 0, c = 0;
                    if (std::sscanf(v.c_str(), "%d,%d,%d", &a, &b, &c) >= 1)
                    {
                        cfg.bindings[i].keyPrimary = std::clamp(a, kWheelDown, 512);
                        cfg.bindings[i].keySecondary = std::clamp(b, kWheelDown, 512);
                        cfg.bindings[i].padButton = std::clamp(c, 0, 17);
                    }
                    break;
                }
            }
        }
        if (outStatus)
            *outStatus = "Loaded " + path;
        return true;
    }

    inline bool saveControlsIniLocked(const ControlConfig &cfg, std::string *outStatus = nullptr)
    {
        const std::string path = controlsPath();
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
                *outStatus = "Failed to write " + path;
            return false;
        }
        out << "[Bindings]\n";
        for (int i = 0; i < kActionCount; ++i)
        {
            const ActionBinding &b = cfg.bindings[i];
            out << kActionMeta[i].iniKey << "=" << b.keyPrimary << "," << b.keySecondary << "," << b.padButton << "\n";
        }
        out << "\n[Accessibility]\n";
        out << "hold_mash_enabled=" << (cfg.holdMashEnabled ? 1 : 0) << "\n";
        out << "hold_mash_mask=" << static_cast<unsigned>(cfg.holdMashMask) << "\n";
        out << "hold_mash_hz=" << cfg.holdMashHz << "\n";
        out << "hold_mash_delay_ms=" << cfg.holdMashDelayMs << "\n";
        out.flush();
        if (outStatus)
            *outStatus = "Saved " + path;
        return true;
    }

    inline void init()
    {
        std::call_once(ctrlInitOnce(), []() {
            std::lock_guard<std::mutex> lock(ctrlMutex());
            loadControlsIniLocked(ctrlState());
        });
    }

    inline ControlConfig snapshot()
    {
        init();
        std::lock_guard<std::mutex> lock(ctrlMutex());
        return ctrlState();
    }

    inline void setBinding(int actionIdx, int slot, int code)
    {
        if (actionIdx < 0 || actionIdx >= kActionCount)
            return;
        init();
        std::lock_guard<std::mutex> lock(ctrlMutex());
        ActionBinding &b = ctrlState().bindings[actionIdx];
        if (slot == 0)
            b.keyPrimary = std::clamp(code, kWheelDown, 512);
        else if (slot == 1)
            b.keySecondary = std::clamp(code, kWheelDown, 512);
        else if (slot == 2)
            b.padButton = std::clamp(code, 0, 17);
    }

    inline void setHoldMash(bool enabled, uint16_t mask, int hz, int delayMs)
    {
        init();
        std::lock_guard<std::mutex> lock(ctrlMutex());
        ControlConfig &c = ctrlState();
        c.holdMashEnabled = enabled;
        c.holdMashMask = mask;
        c.holdMashHz = std::clamp(hz, 8, 20);
        c.holdMashDelayMs = std::clamp(delayMs, 50, 400);
    }

    inline bool loadControlsIni(std::string *outStatus = nullptr)
    {
        init();
        std::lock_guard<std::mutex> lock(ctrlMutex());
        return loadControlsIniLocked(ctrlState(), outStatus);
    }

    inline bool saveControlsIni(std::string *outStatus = nullptr)
    {
        init();
        std::lock_guard<std::mutex> lock(ctrlMutex());
        return saveControlsIniLocked(ctrlState(), outStatus);
    }

    inline void resetDefaults()
    {
        init();
        std::lock_guard<std::mutex> lock(ctrlMutex());
        ControlConfig &c = ctrlState();
        c.bindings = kDefaultBindings;
        c.holdMashEnabled = false;
        c.holdMashMask = 0u;
        c.holdMashHz = 15;
        c.holdMashDelayMs = 150;
    }

    inline void applyPcMousePreset()
    {
        init();
        std::lock_guard<std::mutex> lock(ctrlMutex());
        auto &b = ctrlState().bindings;
        b = kDefaultBindings;
        b[LS_Up] = {87, 0, 0};     // W
        b[LS_Down] = {83, 0, 0};   // S
        b[LS_Left] = {65, 0, 0};   // A
        b[LS_Right] = {68, 0, 0};  // D
        b[Up] = {265, 0, 1};       // Up Arrow
        b[Down] = {264, 0, 3};     // Down Arrow
        b[Left] = {263, 0, 4};     // Left Arrow
        b[Right] = {262, 0, 2};    // Right Arrow
        b[Square] = {kMouseLeft, 90, 8};     // Mouse1 / Z
        b[Triangle] = {kMouseRight, 86, 5};  // Mouse2 / V
        b[Cross] = {32, 88, 7};              // Space / X
        b[Circle] = {69, 256, 6};            // E / Esc
        b[L1] = {81, kMouseSide1, 9};        // Q / Mouse4
        b[R1] = {340, kMouseSide2, 11};      // LShift / Mouse5
        b[L2] = {82, 0, 10};                 // R
        b[R2] = {70, 0, 12};                 // F
        b[Start] = {257, 0, 15};             // Enter
        b[Select] = {258, 0, 13};            // Tab
    }
} // namespace basara::controls
