#include "runtime/ps2_pad.h"
#include "runtime/basara_settings.h"
#include "runtime/basara_controls.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef NOGDI
#define NOGDI
#endif
#ifndef NOUSER
#define NOUSER
#endif
#include <windows.h>
#include <xinput.h>
#endif
#define BASARA_DISCORD_RPC_IMPL
#include "runtime/discord_rpc_win.h"
#include "ps2_host_backend.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace
{
    constexpr uint8_t kPadAnalogMarker = 0x73;
    constexpr uint8_t kPadStickCenter = 0x80;

    constexpr uint16_t PAD_LEFT = 0x0080u;
    constexpr uint16_t PAD_DOWN = 0x0040u;
    constexpr uint16_t PAD_RIGHT = 0x0020u;
    constexpr uint16_t PAD_UP = 0x0010u;
    constexpr uint16_t PAD_START = 0x0008u;
    constexpr uint16_t PAD_R3 = 0x0004u;
    constexpr uint16_t PAD_L3 = 0x0002u;
    constexpr uint16_t PAD_SELECT = 0x0001u;
    constexpr uint16_t PAD_SQUARE = 0x8000u;
    constexpr uint16_t PAD_CROSS = 0x4000u;
    constexpr uint16_t PAD_CIRCLE = 0x2000u;
    constexpr uint16_t PAD_TRIANGLE = 0x1000u;
    constexpr uint16_t PAD_R1 = 0x0800u;
    constexpr uint16_t PAD_L1 = 0x0400u;
    constexpr uint16_t PAD_R2 = 0x0200u;
    constexpr uint16_t PAD_L2 = 0x0100u;

    std::once_flag g_padEnvOnce;
    std::atomic<bool> g_padRumbleEnabled{true};
    std::atomic<bool> g_padP2UsesFirstGamepad{false};
    std::atomic<float> g_mouseRx{0.0f};
    std::atomic<float> g_mouseRy{0.0f};
    std::atomic<int64_t> g_wheelUpUntilMs{0};
    std::atomic<int64_t> g_wheelDownUntilMs{0};
    std::atomic<bool> g_mouseBtnsSuppressed{false};
    bool g_mouseCursorLocked = false;

    int64_t steadyNowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    bool isHostBindingDown(int code)
    {
        if (code == 0)
            return false;
        if (code > 0)
            return IsKeyDown(code);
        if (g_mouseBtnsSuppressed.load(std::memory_order_relaxed))
            return false;
        switch (code)
        {
        case basara::controls::kMouseLeft: return IsMouseButtonDown(MOUSE_BUTTON_LEFT);
        case basara::controls::kMouseRight: return IsMouseButtonDown(MOUSE_BUTTON_RIGHT);
        case basara::controls::kMouseMiddle: return IsMouseButtonDown(MOUSE_BUTTON_MIDDLE);
        case basara::controls::kMouseSide1: return IsMouseButtonDown(MOUSE_BUTTON_SIDE);
        case basara::controls::kMouseSide2: return IsMouseButtonDown(MOUSE_BUTTON_EXTRA);
        case basara::controls::kWheelUp: return steadyNowMs() < g_wheelUpUntilMs.load(std::memory_order_relaxed);
        case basara::controls::kWheelDown: return steadyNowMs() < g_wheelDownUntilMs.load(std::memory_order_relaxed);
        default: return false;
        }
    }

    void initPadEnvOnce()
    {
        std::call_once(g_padEnvOnce, []() {
            basara::settings::init();
            basara::controls::init();
            g_padRumbleEnabled.store(basara::settings::rumble(), std::memory_order_relaxed);
            g_padP2UsesFirstGamepad.store(basara::settings::p2FirstGamepad(), std::memory_order_relaxed);
        });
    }

    int findRaylibGamepadByOrdinal(int ordinal)
    {
        if (ordinal < 0 || !IsWindowReady())
        {
            return -1;
        }
        int seen = 0;
        for (int i = 0; i < 4; ++i)
        {
            if (IsGamepadAvailable(i))
            {
                if (seen == ordinal)
                {
                    return i;
                }
                ++seen;
            }
        }
        return -1;
    }

    int countRaylibGamepads()
    {
        if (!IsWindowReady())
        {
            return 0;
        }
        int seen = 0;
        for (int i = 0; i < 4; ++i)
        {
            if (IsGamepadAvailable(i))
            {
                ++seen;
            }
        }
        return seen;
    }

    uint8_t axisFloatToByte(float v, float deadzone, float sensitivity)
    {
        if (std::fabs(v) <= deadzone)
        {
            return kPadStickCenter;
        }
        const float sign = (v < 0.0f) ? -1.0f : 1.0f;
        const float denom = std::max(0.001f, 1.0f - deadzone);
        const float rescaled = std::clamp(((std::fabs(v) - deadzone) / denom) * sensitivity, 0.0f, 1.0f);
        const float scaled = 128.0f + (sign * rescaled) * 127.0f;
        return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(scaled)), 0, 255));
    }

    void mapStickPairToBytes(float rawX,
                             float rawY,
                             float deadzone,
                             float sensitivity,
                             uint8_t &outX,
                             uint8_t &outY)
    {
        const float dz = std::clamp(deadzone, 0.0f, 0.45f);
        const float mag = std::sqrt(rawX * rawX + rawY * rawY);
        if (!(mag > dz) || mag <= 1e-6f)
        {
            outX = kPadStickCenter;
            outY = kPadStickCenter;
            return;
        }
        const float ux = rawX / mag;
        const float uy = rawY / mag;
        const float denom = std::max(0.001f, 1.0f - dz);
        const float norm = std::min(1.0f, (mag - dz) / denom);
        // Preserve smooth circular steering in inner deflections, while gently boosting
        // outer circular diagonals toward DualShock 2 corner reach so running doesn't stutter.
        const float rimBlend = std::clamp((norm - 0.35f) / 0.65f, 0.0f, 1.0f);
        const float maxAxis = std::max(std::fabs(ux), std::fabs(uy));
        const float cornerFactor = (maxAxis > 1e-4f) ? (1.0f / std::max(0.78f, maxAxis)) : 1.0f;
        const float effective = norm * (1.0f + rimBlend * (cornerFactor - 1.0f)) * sensitivity;
        const float sx = std::clamp(ux * effective, -1.0f, 1.0f);
        const float sy = std::clamp(uy * effective, -1.0f, 1.0f);
        outX = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(128.0f + sx * 127.0f)), 0, 255));
        outY = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(128.0f + sy * 127.0f)), 0, 255));
    }

#ifdef _WIN32
    using PfnXInputGetState = DWORD(WINAPI *)(DWORD, XINPUT_STATE *);
    using PfnXInputSetState = DWORD(WINAPI *)(DWORD, XINPUT_VIBRATION *);

    std::mutex g_xinputMutex;
    bool g_xinputResolved = false;
    HMODULE g_xinputModule = nullptr;
    PfnXInputGetState g_xinputGetState = nullptr;
    PfnXInputSetState g_xinputSetState = nullptr;
    int g_lastActiveXInputUser[2] = {-1, -1};

    void resolveXInputLocked()
    {
        if (g_xinputResolved)
        {
            return;
        }
        g_xinputResolved = true;
        const char *const candidates[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
        for (const char *dllName : candidates)
        {
            HMODULE mod = LoadLibraryA(dllName);
            if (!mod)
            {
                continue;
            }
            auto setFn = reinterpret_cast<PfnXInputSetState>(GetProcAddress(mod, "XInputSetState"));
            auto getFn = reinterpret_cast<PfnXInputGetState>(GetProcAddress(mod, "XInputGetState"));
            if (setFn)
            {
                g_xinputModule = mod;
                g_xinputSetState = setFn;
                g_xinputGetState = getFn;
                return;
            }
            FreeLibrary(mod);
        }
    }

    int findXInputUserForOrdinalLocked(int ordinal)
    {
        if (ordinal < 0 || ordinal >= 4)
        {
            return -1;
        }
        if (!g_xinputGetState)
        {
            return ordinal;
        }
        int seen = 0;
        for (DWORD u = 0; u < 4u; ++u)
        {
            XINPUT_STATE st{};
            if (g_xinputGetState(u, &st) == ERROR_SUCCESS)
            {
                if (seen == ordinal)
                {
                    return static_cast<int>(u);
                }
                ++seen;
            }
        }
        return -1;
    }

    bool tryReadXInputAxesDirect(int ordinal, int raylibPadCount, float &lx, float &ly, float &rx, float &ry)
    {
        if (ordinal < 0 || ordinal >= 4)
        {
            return false;
        }
        std::lock_guard<std::mutex> lock(g_xinputMutex);
        resolveXInputLocked();
        if (!g_xinputGetState)
        {
            return false;
        }
        int xinputCount = 0;
        XINPUT_STATE matchedState{};
        bool found = false;
        for (DWORD u = 0; u < 4u; ++u)
        {
            XINPUT_STATE st{};
            if (g_xinputGetState(u, &st) == ERROR_SUCCESS)
            {
                if (xinputCount == ordinal)
                {
                    matchedState = st;
                    found = true;
                }
                ++xinputCount;
            }
        }
        if (!found || xinputCount != raylibPadCount)
        {
            return false;
        }
        auto normShort = [](SHORT v) -> float {
            return (v < 0) ? (static_cast<float>(v) / 32768.0f) : (static_cast<float>(v) / 32767.0f);
        };
        lx = normShort(matchedState.Gamepad.sThumbLX);
        ly = -normShort(matchedState.Gamepad.sThumbLY);
        rx = normShort(matchedState.Gamepad.sThumbRX);
        ry = -normShort(matchedState.Gamepad.sThumbRY);
        return true;
    }
#endif
}

void ps2LoadHostControllerDb()
{
    static std::once_flag s_dbOnce;
    std::call_once(s_dbOnce, []() {
        const char *envPath = std::getenv("BASARA_GAMECONTROLLER_DB");
        std::vector<std::filesystem::path> candidates;
        if (envPath && *envPath)
            candidates.emplace_back(envPath);
        candidates.emplace_back("resources/game_controller_db.txt");
        candidates.emplace_back("game_controller_db.txt");
#ifdef _WIN32
        {
            wchar_t exeBuf[MAX_PATH]{};
            const DWORD n = ::GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
            if (n > 0 && n < MAX_PATH)
            {
                const std::filesystem::path exeDir = std::filesystem::path(exeBuf).parent_path();
                candidates.push_back(exeDir / "resources" / "game_controller_db.txt");
                candidates.push_back(exeDir.parent_path() / "resources" / "game_controller_db.txt");
            }
        }
#endif
        candidates.emplace_back("D:\\PCSX2\\resources\\game_controller_db.txt");
        for (const auto &path : candidates)
        {
            if (path.empty())
                continue;
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (!in.is_open())
                continue;
            const std::streamoff sz = in.tellg();
            if (sz <= 0 || sz > 4 * 1024 * 1024)
                continue;
            in.seekg(0, std::ios::beg);
            std::string buf(static_cast<size_t>(sz), '\0');
            if (!in.read(buf.data(), sz))
                continue;
            const int ok = SetGamepadMappings(buf.c_str());
            std::fprintf(stderr, "[basara-pad] loaded controller DB %s (%lld bytes, ok=%d)\n",
                         path.string().c_str(), static_cast<long long>(sz), ok);
            return;
        }
    });
}

void ps2SetPadRumbleEnabled(bool enabled)
{
    initPadEnvOnce();
    basara::settings::setRumble(enabled);
    g_padRumbleEnabled.store(enabled, std::memory_order_relaxed);
    if (!enabled)
    {
        void ps2SilenceAllHostPadActuators();
        ps2SilenceAllHostPadActuators();
    }
}

bool ps2GetPadRumbleEnabled()
{
    initPadEnvOnce();
    return g_padRumbleEnabled.load(std::memory_order_relaxed);
}

void ps2SetPadP2UsesFirstGamepad(bool enabled)
{
    initPadEnvOnce();
    basara::settings::setP2FirstGamepad(enabled);
    if (g_padP2UsesFirstGamepad.exchange(enabled, std::memory_order_relaxed) != enabled)
    {
        void ps2SilenceAllHostPadActuators();
        ps2SilenceAllHostPadActuators();
    }
}

bool ps2GetPadP2UsesFirstGamepad()
{
    initPadEnvOnce();
    return g_padP2UsesFirstGamepad.load(std::memory_order_relaxed);
}

void ps2SetHostPadActuators(int port, int slot, uint8_t smallMotor, uint8_t largeMotor)
{
    if (port < 0 || port >= 2 || slot != 0)
    {
        return;
    }
    initPadEnvOnce();

#ifdef _WIN32
    std::lock_guard<std::mutex> lock(g_xinputMutex);
    resolveXInputLocked();
    if (!g_xinputSetState)
    {
        return;
    }

    const bool p2First = g_padP2UsesFirstGamepad.load(std::memory_order_relaxed);
    const bool enabled = g_padRumbleEnabled.load(std::memory_order_relaxed);

    int targetOrdinal = port;
    if (p2First)
    {
        targetOrdinal = (port == 1) ? 0 : -1;
    }

    int targetUser = -1;
    if (enabled && targetOrdinal >= 0)
    {
        targetUser = findXInputUserForOrdinalLocked(targetOrdinal);
    }

    const int prevUser = g_lastActiveXInputUser[port];
    if (prevUser >= 0 && prevUser != targetUser)
    {
        XINPUT_VIBRATION zeroVib{};
        g_xinputSetState(static_cast<DWORD>(prevUser), &zeroVib);
        g_lastActiveXInputUser[port] = -1;
    }

    if (targetUser < 0)
    {
        return;
    }

    XINPUT_VIBRATION vib{};
    if (enabled && (smallMotor != 0u || largeMotor != 0u))
    {
        const float strength = static_cast<float>(std::clamp(basara::settings::rumbleStrength(), 0, 100)) / 100.0f;
        const uint32_t leftScaled = static_cast<uint32_t>(static_cast<float>(static_cast<uint32_t>(largeMotor) * 257u) * strength);
        const uint32_t rightScaled = static_cast<uint32_t>((smallMotor ? 65535.0f : 0.0f) * strength);
        vib.wLeftMotorSpeed = static_cast<WORD>(std::min<uint32_t>(leftScaled, 0xFFFFu));
        vib.wRightMotorSpeed = static_cast<WORD>(std::min<uint32_t>(rightScaled, 0xFFFFu));
        g_lastActiveXInputUser[port] = targetUser;
    }
    else
    {
        g_lastActiveXInputUser[port] = -1;
    }
    g_xinputSetState(static_cast<DWORD>(targetUser), &vib);
#else
    (void)smallMotor;
    (void)largeMotor;
#endif
}

void ps2SilenceAllHostPadActuators()
{
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(g_xinputMutex);
    if (!g_xinputSetState)
    {
        return;
    }
    XINPUT_VIBRATION zeroVib{};
    for (DWORD u = 0; u < 4u; ++u)
    {
        g_xinputSetState(u, &zeroVib);
    }
    g_lastActiveXInputUser[0] = -1;
    g_lastActiveXInputUser[1] = -1;
#endif
}

bool PSPadBackend::readState(int port, int slot, uint8_t *data, size_t size)
{
    if (!data || size < 32 || port < 0 || port >= 2 || slot != 0)
        return false;

    initPadEnvOnce();
    std::memset(data, 0, 32);
    data[0] = 0x01;
    data[1] = kPadAnalogMarker;
    data[2] = 0xFF;
    data[3] = 0xFF;
    data[4] = data[5] = data[6] = data[7] = kPadStickCenter;

    if (!IsWindowReady())
    {
        return true;
    }

    static std::array<std::array<std::chrono::steady_clock::time_point, 16>, 2> s_holdStart{};
    static std::array<uint16_t, 2> s_prevRaw{0u, 0u};

    if (basara::settings::uiOverlayVisible())
    {
        s_prevRaw[port] = 0u;
        return true;
    }

    uint16_t rawPressed = 0u;
    const auto cfg = basara::controls::snapshot();
    const bool p2First = g_padP2UsesFirstGamepad.load(std::memory_order_relaxed);
    const int gamepadOrdinal = p2First ? ((port == 1) ? 0 : -1) : port;
    const int gamepad = findRaylibGamepadByOrdinal(gamepadOrdinal);
    const bool readKeyboard = (port == 0);

    for (int i = 0; i < basara::controls::kButtonActionCount; ++i)
    {
        const auto &b = cfg.bindings[i];
        const uint16_t mask = basara::controls::kActionMeta[i].padMask;
        bool down = false;
        if (gamepad >= 0 && b.padButton > 0 && IsGamepadButtonDown(gamepad, b.padButton))
            down = true;
        if (!down && readKeyboard)
        {
            if (isHostBindingDown(b.keyPrimary) || isHostBindingDown(b.keySecondary))
            {
                down = true;
            }
        }
        if (down)
            rawPressed |= mask;
    }

    if (gamepad >= 0)
    {
        const float stickDz = basara::settings::stickDeadzone();
        const float stickSens = basara::settings::stickScale();
        float lx = 0.0f, ly = 0.0f, rx = 0.0f, ry = 0.0f;
#ifdef _WIN32
        const bool gotXInput = tryReadXInputAxesDirect(gamepadOrdinal, countRaylibGamepads(), lx, ly, rx, ry);
#else
        const bool gotXInput = false;
#endif
        if (!gotXInput)
        {
            lx = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_X);
            ly = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_Y);
            rx = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_X);
            ry = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_Y);
        }
        mapStickPairToBytes(lx, ly, stickDz, stickSens, data[6], data[7]);
        mapStickPairToBytes(rx, ry, stickDz, stickSens, data[4], data[5]);
    }

    if (readKeyboard)
    {
        auto kbAxis = [&](int posIdx, int negIdx) -> float {
            float v = 0.0f;
            const auto &pb = cfg.bindings[posIdx];
            const auto &nb = cfg.bindings[negIdx];
            if (isHostBindingDown(pb.keyPrimary) || isHostBindingDown(pb.keySecondary))
                v += 1.0f;
            if (isHostBindingDown(nb.keyPrimary) || isHostBindingDown(nb.keySecondary))
                v -= 1.0f;
            return v;
        };
        const float kbLX = kbAxis(basara::controls::LS_Right, basara::controls::LS_Left);
        const float kbLY = kbAxis(basara::controls::LS_Down, basara::controls::LS_Up);
        if (kbLX != 0.0f)
            data[6] = axisFloatToByte(kbLX, 0.0f, 1.0f);
        if (kbLY != 0.0f)
            data[7] = axisFloatToByte(kbLY, 0.0f, 1.0f);
        const float kbRX = kbAxis(basara::controls::RS_Right, basara::controls::RS_Left);
        const float kbRY = kbAxis(basara::controls::RS_Down, basara::controls::RS_Up);
        if (kbRX != 0.0f)
            data[4] = axisFloatToByte(kbRX, 0.0f, 1.0f);
        if (kbRY != 0.0f)
            data[5] = axisFloatToByte(kbRY, 0.0f, 1.0f);
        if (basara::settings::mouseCamera())
        {
            const float mx = g_mouseRx.load(std::memory_order_relaxed);
            const float my = g_mouseRy.load(std::memory_order_relaxed);
            if (std::fabs(mx) > 0.01f)
                data[4] = axisFloatToByte(mx, 0.0f, 1.0f);
            if (std::fabs(my) > 0.01f)
                data[5] = axisFloatToByte(my, 0.0f, 1.0f);
        }
    }

    uint16_t btns = static_cast<uint16_t>(~rawPressed);
    if (cfg.holdMashEnabled && cfg.holdMashMask != 0u)
    {
        const bool stickMoving = (std::abs(static_cast<int>(data[6]) - 128) > 24) ||
                                 (std::abs(static_cast<int>(data[7]) - 128) > 24);
        const bool multiButtonChord = (rawPressed & static_cast<uint16_t>(rawPressed - 1u)) != 0u;
        // GOW-57: keep L1/R1/L2/R2 steady during stick movement or multi-button chords
        // so Basara Arts / Lock-on / Dash combos never drop due to hold-to-mash pulsing.
        const uint16_t protectedShoulderMask = (stickMoving || multiButtonChord) ? 0x0F00u : 0u;
        const auto now = std::chrono::steady_clock::now();
        const double periodMs = 1000.0 / static_cast<double>(std::clamp(cfg.holdMashHz, 8, 20));
        for (int i = 0; i < basara::controls::kButtonActionCount; ++i)
        {
            const uint16_t mask = basara::controls::kActionMeta[i].padMask;
            if ((cfg.holdMashMask & mask) == 0u || (protectedShoulderMask & mask) != 0u)
                continue;
            const bool isDown = (rawPressed & mask) != 0u;
            const bool wasDown = (s_prevRaw[port] & mask) != 0u;
            if (isDown && !wasDown)
            {
                s_holdStart[port][i] = now;
            }
            else if (isDown)
            {
                const double elapsedMs = std::chrono::duration<double, std::milli>(now - s_holdStart[port][i]).count();
                if (elapsedMs >= static_cast<double>(cfg.holdMashDelayMs))
                {
                    const double phase = std::fmod(elapsedMs - static_cast<double>(cfg.holdMashDelayMs), periodMs);
                    if (phase >= periodMs * 0.5)
                        btns |= mask; // release half-cycle for rapid mash
                }
            }
        }
    }
    s_prevRaw[port] = rawPressed;

    data[2] = static_cast<uint8_t>(btns & 0xFF);
    data[3] = static_cast<uint8_t>(btns >> 8);
    return true;
}

void ps2PumpHostMouseFrame()
{
    initPadEnvOnce();
    if (!IsWindowReady())
        return;

    const bool overlayOpen = basara::settings::uiOverlayVisible();
    const bool focused = IsWindowFocused();
    g_mouseBtnsSuppressed.store(overlayOpen || !focused, std::memory_order_relaxed);

    const bool wantLock = basara::settings::mouseCamera() && focused && !overlayOpen;
    if (wantLock != g_mouseCursorLocked)
    {
        if (wantLock)
        {
            DisableCursor();
            (void)GetMouseDelta(); // discard warp jump on first capture frame
        }
        else
        {
            EnableCursor();
        }
        g_mouseCursorLocked = wantLock;
    }

    if (wantLock)
    {
        const Vector2 delta = GetMouseDelta();
        const float sens = basara::settings::mouseSensitivity() * 0.065f;
        const float invY = basara::settings::mouseInvertY() ? -1.0f : 1.0f;
        const float prevX = g_mouseRx.load(std::memory_order_relaxed);
        const float prevY = g_mouseRy.load(std::memory_order_relaxed);
        const float nextX = std::clamp(prevX * 0.45f + delta.x * sens, -1.0f, 1.0f);
        const float nextY = std::clamp(prevY * 0.45f + delta.y * sens * invY, -1.0f, 1.0f);
        g_mouseRx.store((std::fabs(nextX) < 0.005f) ? 0.0f : nextX, std::memory_order_relaxed);
        g_mouseRy.store((std::fabs(nextY) < 0.005f) ? 0.0f : nextY, std::memory_order_relaxed);
    }
    else
    {
        g_mouseRx.store(0.0f, std::memory_order_relaxed);
        g_mouseRy.store(0.0f, std::memory_order_relaxed);
    }

    if (!overlayOpen && focused)
    {
        const float wheel = GetMouseWheelMove();
        const int64_t nowMs = steadyNowMs();
        if (wheel > 0.1f)
            g_wheelUpUntilMs.store(nowMs + 55, std::memory_order_relaxed);
        else if (wheel < -0.1f)
            g_wheelDownUntilMs.store(nowMs + 55, std::memory_order_relaxed);
    }
}

void ps2ReleaseHostMouseCapture()
{
    if (g_mouseCursorLocked && IsWindowReady())
    {
        EnableCursor();
        g_mouseCursorLocked = false;
    }
    g_mouseRx.store(0.0f, std::memory_order_relaxed);
    g_mouseRy.store(0.0f, std::memory_order_relaxed);
}
