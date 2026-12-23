#pragma once

#include "runtime/basara_settings.h"
#include "runtime/mod_loader.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
extern "C" __declspec(dllimport) unsigned long __stdcall mciSendStringA(const char *cmd, char *ret, unsigned int retLen, void *cb);
#else
namespace basara::remaster::audio_bridge
{
    bool playCustomMusic(const char *path, float volume);
    void updateCustomMusic(float volume);
    void stopCustomMusic();
} // namespace basara::remaster::audio_bridge
#endif

namespace basara::remaster
{
    // Lock-free V1 Stylized Visual toggles read directly on the GL render thread.
    inline std::atomic<int> g_v1SunShafts{0};     // 0=Off, 1=Low, 2=High
    inline std::atomic<bool> g_v1AnimeEdge{false};
    inline std::atomic<bool> g_v1CinemaGrade{false};
    inline std::atomic<bool> g_v1PhotoDof{false};
    inline std::atomic<int> g_r1ColorblindMode{0}; // 0=Off, 1=Protanopia, 2=Deuteranopia, 3=Tritanopia

    inline int v1SunShafts() { return g_v1SunShafts.load(std::memory_order_relaxed); }
    inline void setV1SunShafts(int v) { g_v1SunShafts.store(v < 0 ? 0 : (v > 2 ? 2 : v), std::memory_order_relaxed); }
    inline bool v1AnimeEdge() { return g_v1AnimeEdge.load(std::memory_order_relaxed); }
    inline void setV1AnimeEdge(bool v) { g_v1AnimeEdge.store(v, std::memory_order_relaxed); }
    inline bool v1CinemaGrade() { return g_v1CinemaGrade.load(std::memory_order_relaxed); }
    inline void setV1CinemaGrade(bool v) { g_v1CinemaGrade.store(v, std::memory_order_relaxed); }
    inline bool v1PhotoDof() { return g_v1PhotoDof.load(std::memory_order_relaxed); }
    inline void setV1PhotoDof(bool v) { g_v1PhotoDof.store(v, std::memory_order_relaxed); }
    inline int r1ColorblindMode() { return g_r1ColorblindMode.load(std::memory_order_relaxed); }
    inline void setR1ColorblindMode(int v) { g_r1ColorblindMode.store(v < 0 ? 0 : (v > 3 ? 3 : v), std::memory_order_relaxed); }

    // Lock-free R5 Experimental atomics (all default OFF / 60 Hz / Stereo).
    inline std::atomic<int> g_r5SmoothMotionHz{60};
    inline std::atomic<int> g_r5AudioChannels{0};    // 0=Stereo, 1=5.1, 2=7.1
    inline std::atomic<bool> g_r5ReplayBuffer{false};
    inline std::atomic<bool> g_r5LevelBLighting{false};
    inline std::atomic<bool> g_r5TemporalAA{false};

    inline int r5SmoothMotionHz() { return g_r5SmoothMotionHz.load(std::memory_order_relaxed); }
    inline void setR5SmoothMotionHz(int hz) { g_r5SmoothMotionHz.store((hz == 240) ? 240 : ((hz == 120) ? 120 : 60), std::memory_order_relaxed); }
    inline int r5AudioChannels() { return g_r5AudioChannels.load(std::memory_order_relaxed); }
    inline void setR5AudioChannels(int ch) { g_r5AudioChannels.store(ch < 0 ? 0 : (ch > 2 ? 2 : ch), std::memory_order_relaxed); }
    inline bool r5ReplayBuffer() { return g_r5ReplayBuffer.load(std::memory_order_relaxed); }
    inline void setR5ReplayBuffer(bool v) { g_r5ReplayBuffer.store(v, std::memory_order_relaxed); }
    inline bool r5LevelBLighting() { return g_r5LevelBLighting.load(std::memory_order_relaxed); }
    inline void setR5LevelBLighting(bool v) { g_r5LevelBLighting.store(v, std::memory_order_relaxed); }
    inline bool r5TemporalAA() { return g_r5TemporalAA.load(std::memory_order_relaxed); }
    inline void setR5TemporalAA(bool v) { g_r5TemporalAA.store(v, std::memory_order_relaxed); }

    struct BalanceModInfo
    {
        std::string packName;
        std::string displayName;
        std::filesystem::path iniPath;
    };

    struct BalanceParams
    {
        float damageTakenMult = 1.0f;
        float basaraGainMult = 1.0f;
        float basaraRegenPerSec = 0.0f;
        float hpRegenPerSec = 0.0f;
        int driveOrbStart = 0;
        bool active = false;
    };

    struct AchievementDef
    {
        const char *id;
        const char *titleEn;
        const char *titleId;
        const char *descEn;
        const char *descId;
        bool unlocked = false;
    };

    struct ShaderPresetInfo
    {
        std::string packName;
        std::string displayName;
        std::filesystem::path iniPath;
    };

    struct CodexEntry
    {
        const char *name;
        const char *clan;
        const char *summaryEn;
        const char *summaryId;
    };

    inline constexpr CodexEntry kCodex[] = {
        {"Date Masamune", "Date Clan",
         "Lord of Oshu known as the One-Eyed Dragon. Ambitious, sharp, and eager to challenge the entire realm.",
         "Penguasa Oshu yang dijuluki Naga Bermata Satu. Ambisius, tajam, dan siap menantang seluruh negeri."},
        {"Sanada Yukimura", "Takeda Clan",
         "A fiercely loyal young samurai devoted to Takeda Shingen, famed for blazing spearwork and rival duels with Masamune.",
         "Samurai muda yang sangat setia kepada Takeda Shingen, dikenal lewat tombak membara dan rivalitasnya dengan Masamune."},
        {"Oda Nobunaga", "Oda Clan",
         "The ruthless Demon King of the Sixth Heaven who unified much of central Japan through iron will and firearms.",
         "Raja Iblis Langit Keenam yang tanpa ampun, mempersatukan sebagian besar Jepang tengah dengan tekad besi dan senjata api."},
        {"Oichi", "Azai / Oda",
         "Younger sister of Oda Nobunaga and wife of Azai Nagamasa, caught tragically between family duty and devotion.",
         "Adik Oda Nobunaga sekaligus istri Azai Nagamasa yang terjebak di antara ikatan keluarga dan kesetiaan."},
        {"Azai Nagamasa", "Azai Clan",
         "Honor-bound lord of Omi who chose to uphold his vow to the Asakura clan even against his brother-in-law Nobunaga.",
         "Penguasa Omi yang menjunjung tinggi kehormatan, memilih menepati sumpah pada klan Asakura meski melawan Nobunaga."},
        {"Katakura Kojuro", "Date Clan",
         "The Dragon's Right Eye — Masamune's calm, fiercely protective strategist and swordmaster.",
         "Mata Kanan Sang Naga — ahli strategi dan pendekar tenang yang selalu melindungi Masamune."},
        {"Uesugi Kenshin", "Uesugi Clan",
         "The God of War of Echigo, celebrated for disciplined cavalry tactics and his long rivalry with Takeda Shingen.",
         "Dewa Perang dari Echigo yang terkenal dengan taktik kavaleri disiplin serta rivalitas panjang melawan Takeda Shingen."},
        {"Takeda Shingen", "Takeda Clan",
         "The Tiger of Kai, master strategist who forged the formidable Takeda cavalry and mentored Sanada Yukimura.",
         "Harimau dari Kai, ahli strategi ulung yang membangun kavaleri tangguh dan membimbing Sanada Yukimura."},
        {"Matsunaga Hisahide", "Independent",
         "A calculating warlord infamous for destroying his rivals' prized treasures and bending the realm to his whims.",
         "Panglima perang licik yang terkenal menghancurkan pusaka berharga lawan-lawannya demi kesenangannya sendiri."},
        {"Fuma Kotaro", "Hojo Clan",
         "Silent shinobi leader serving the Hojo clan, moving across the battlefield like wind and shadow.",
         "Pemimpin shinobi senyap yang mengabdi pada klan Hojo, bergerak di medan perang bagaikan angin dan bayangan."},
        {"Maeda Keiji", "Maeda Clan",
         "Free-spirited wanderer who values laughter, honor, and friendship above status or conquest.",
         "Pengembara berjiwa bebas yang lebih menghargai tawa, kehormatan, dan persahabatan dibanding tahta."},
        {"Chosokabe Motochika", "Chosokabe Clan",
         "Bold lord of Shikoku who rules the western seas with fearless swagger and fierce loyalty to his crew.",
         "Penguasa pemberani dari Shikoku yang mengarungi lautan barat bersama pasukannya yang setia."},
    };

    inline constexpr const char *kPlayableRoster[] = {
        "Date Masamune", "Sanada Yukimura", "Oda Nobunaga", "Noh", "Mori Ranmaru",
        "Akechi Mitsuhide", "Uesugi Kenshin", "Kasuga", "Takeda Shingen", "Sarutobi Sasuke",
        "Toyotomi Hideyoshi", "Takenaka Hanbei", "Mori Motonari", "Chosokabe Motochika",
        "Honda Tadakatsu", "Tokugawa Ieyasu", "Maeda Keiji", "Maeda Toshiie", "Matsu",
        "Shimazu Yoshihiro", "Imagawa Yoshimoto", "Hojo Ujimasa", "Itsuki", "Xavi",
        "Katakura Kojuro", "Azai Nagamasa", "Oichi", "Miyamoto Musashi", "Fuma Kotaro", "Matsunaga Hisahide",
    };

    struct State
    {
        std::mutex mutex;
        bool loaded = false;
        bool wasInBattle = false;
        bool wasCleared = false;
        uint32_t stageClears = 0u;
        uint32_t battlesEntered = 0u;
        bool oneHitMode = false;
        bool noHealingMode = false;
        int32_t lastBattleHp = 0;
        // Dynamic Basara Art camera punch (Gameplay #1)
        bool cameraPunchEnabled = false;
        int32_t lastBasara = 0;
        uint8_t lastDriveActive = 0u;
        float punchRemainingSec = 0.0f;
        float punchBaseFov = 100.0f;
        std::string lastPresetMsg;
        bool timerRunning = false;
        double elapsedSec = 0.0;
        std::chrono::steady_clock::time_point timerStart{};
        uint32_t randomizerSeed = 20261220u;
        int pickedCharIdx = 0;
        int pickedStageIdx = 1;
        // Photo Mode (R3)
        bool photoMode = false;
        bool photoCapturedBase = false;
        float photoBaseEye[3] = {0.0f, 0.0f, 0.0f};
        float photoBaseTgt[3] = {0.0f, 0.0f, 0.0f};
        float photoOffX = 0.0f;
        float photoOffY = 0.0f;
        float photoOffZ = 0.0f;
        // Custom Soundtrack scanner (R4)
        bool musicScanned = false;
        std::vector<std::string> customTracks;
        int selectedTrackIdx = -1;
        bool customTrackPlaying = false;
        bool autoStageMusic = true;
        int lastAutoMusicStage = -1;
        std::string currentTrackName;
        // Multi-Shader Preset scanner (Fase 1)
        bool shaderPresetsScanned = false;
        std::vector<ShaderPresetInfo> shaderPresets;
        int activeShaderPresetIdx = -1;
        // Balance Mod Loader (Fase 2)
        bool balanceModsScanned = false;
        std::vector<BalanceModInfo> balanceMods;
        int activeBalanceModIdx = -1;
        BalanceParams balance;
        std::string lastBalanceMsg;
        int32_t prevTickHp = 0;
        int32_t prevTickBasara = 0;
        float hpRegenAccum = 0.0f;
        float basaraRegenAccum = 0.0f;
        // Real In-Stage Randomizer (Fase 2)
        bool inStageRandomizer = false;
        int lastRandomizedStage = -1;
        std::string activeRandomizerMod;
        BalanceParams randBalance;
        // Playable NPC / Boss Unlocker (Fase 4 experimental)
        int bossOverrideCharId = -1;
        // Watchdog & Session Telemetry (R3/R5)
        std::chrono::steady_clock::time_point lastTickTime{};
        double maxTickGapMs = 0.0;
        uint32_t stallCount = 0u;
        std::string lastExportMsg;
        // R1 QoL / Accessibility
        int promptStyle = 0;        // 0=Auto, 1=PS, 2=Xbox, 3=Switch, 4=KB
        int colorblindMode = 0;     // 0=Off, 1=Protanopia, 2=Deuteranopia, 3=Tritanopia
        int autosaveInterval = 0;   // 0=Off, 1=60s, 2=180s, 3=300s
        // R4 Boss Rush & Mod scan
        bool bossRushActive = false;
        uint32_t bossRushClears = 0u;
        bool modsScanned = false;
        std::vector<std::string> modPacks;
        // R5 Experimental R&D toggles
        int smoothMotionHz = 60;    // 60 / 120 / 240
        int audioChannels = 0;      // 0=Stereo, 1=5.1, 2=7.1
        bool replayBufferEnabled = false;
        bool levelBLightingProto = false;
        std::vector<AchievementDef> achievements = {
            {"first_battle", "First Clash", "Pertarungan Pertama", "Enter any battle stage.", "Masuki satu stage pertempuran.", false},
            {"first_clear", "First Victory", "Kemenangan Pertama", "Clear any stage.", "Selesaikan satu stage.", false},
            {"clears_5", "Rising Warlord", "Panglima Muda", "Clear 5 stages total.", "Selesaikan total 5 stage.", false},
            {"clears_15", "Unifier of Japan", "Pemersatu Negeri", "Clear 15 stages total.", "Selesaikan total 15 stage.", false},
            {"full_basara", "Basara Ready", "Basara Siap", "Fill the Basara Gauge to 100%.", "Penuhi bar Basara hingga 100%.", false},
            {"drive_ready", "Sengoku Drive", "Sengoku Drive", "Reach 3 Sengoku Drive orbs.", "Kumpulkan 3 orb Sengoku Drive.", false},
            {"one_hit_clear", "Blade's Edge", "Ujung Pedang", "Clear a stage with One-Hit Challenge enabled.", "Selesaikan stage dengan tantangan One-Hit aktif.", false},
            {"speedrunner", "Swift Conquest", "Penaklukan Kilat", "Clear a stage in under 3 minutes on the timer.", "Selesaikan stage di bawah 3 menit pada timer.", false},
        };
    };

    inline State &state()
    {
        static State s;
        return s;
    }

    inline std::filesystem::path savePath()
    {
        return std::filesystem::path("basara2_achievements.json");
    }

    inline void saveLocked(const State &s)
    {
        std::ofstream out(savePath(), std::ios::trunc);
        if (!out)
            return;
        out << "{\n";
        out << "  \"battles_entered\": " << s.battlesEntered << ",\n";
        out << "  \"stage_clears\": " << s.stageClears << ",\n";
        out << "  \"unlocked\": [";
        bool first = true;
        for (const auto &a : s.achievements)
        {
            if (!a.unlocked)
                continue;
            if (!first)
                out << ", ";
            out << "\"" << a.id << "\"";
            first = false;
        }
        out << "]\n}\n";
    }

    inline void loadLocked(State &s)
    {
        if (s.loaded)
            return;
        s.loaded = true;
        std::ifstream in(savePath());
        if (!in)
            return;
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto readNum = [&](const char *key) -> uint32_t {
            const auto pos = content.find(key);
            if (pos == std::string::npos)
                return 0u;
            const auto col = content.find(':', pos);
            if (col == std::string::npos)
                return 0u;
            return static_cast<uint32_t>(std::strtoul(content.c_str() + col + 1, nullptr, 10));
        };
        s.battlesEntered = readNum("\"battles_entered\"");
        s.stageClears = readNum("\"stage_clears\"");
        for (auto &a : s.achievements)
        {
            const std::string needle = std::string("\"") + a.id + "\"";
            if (content.find(needle) != std::string::npos)
                a.unlocked = true;
        }
    }

    inline bool unlockLocked(State &s, const char *id)
    {
        for (auto &a : s.achievements)
        {
            if (std::strcmp(a.id, id) == 0 && !a.unlocked)
            {
                a.unlocked = true;
                return true;
            }
        }
        return false;
    }

    inline void rollRandomizer(uint32_t seed)
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        s.randomizerSeed = seed ? seed : 1u;
        uint32_t x = s.randomizerSeed;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        s.pickedCharIdx = static_cast<int>(x % (sizeof(kPlayableRoster) / sizeof(kPlayableRoster[0])));
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        s.pickedStageIdx = static_cast<int>((x % 64u) + 1u);
    }

    inline void startTimer()
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        s.timerRunning = true;
        s.timerStart = std::chrono::steady_clock::now();
    }

    inline void stopTimer()
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.timerRunning)
        {
            s.elapsedSec += std::chrono::duration<double>(std::chrono::steady_clock::now() - s.timerStart).count();
            s.timerRunning = false;
        }
    }

    inline void resetTimer()
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        s.timerRunning = false;
        s.elapsedSec = 0.0;
    }

    inline double currentTimerSec()
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.timerRunning)
            return s.elapsedSec + std::chrono::duration<double>(std::chrono::steady_clock::now() - s.timerStart).count();
        return s.elapsedSec;
    }

    inline void playCustomTrackPathLocked(State &s, const std::filesystem::path &fullPath, const std::string &displayName, int trackIdx = -1)
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(fullPath, ec))
            return;
#ifdef _WIN32
        mciSendStringA("close basara_custom_bgm", nullptr, 0u, nullptr);
        const std::string path = std::filesystem::absolute(fullPath, ec).string();
        const std::string openCmd = "open \"" + path + "\" alias basara_custom_bgm";
        if (mciSendStringA(openCmd.c_str(), nullptr, 0u, nullptr) == 0)
        {
            mciSendStringA("play basara_custom_bgm repeat", nullptr, 0u, nullptr);
            s.selectedTrackIdx = trackIdx;
            s.customTrackPlaying = true;
            s.currentTrackName = displayName;
        }
#else
        const std::string path = std::filesystem::absolute(fullPath, ec).string();
        const float vol = basara::settings::bgmVolume() * basara::settings::masterVolume();
        if (audio_bridge::playCustomMusic(path.c_str(), vol))
        {
            s.selectedTrackIdx = trackIdx;
            s.customTrackPlaying = true;
            s.currentTrackName = displayName;
        }
#endif
    }

    inline void playCustomTrackLocked(State &s, int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(s.customTracks.size()))
            return;
        playCustomTrackPathLocked(s, std::filesystem::path("mods/custom_music") / s.customTracks[idx], s.customTracks[idx], idx);
    }

    inline void stopCustomTrackLocked(State &s)
    {
#ifdef _WIN32
        mciSendStringA("stop basara_custom_bgm", nullptr, 0u, nullptr);
        mciSendStringA("close basara_custom_bgm", nullptr, 0u, nullptr);
#else
        audio_bridge::stopCustomMusic();
#endif
        s.customTrackPlaying = false;
        s.selectedTrackIdx = -1;
        s.currentTrackName.clear();
    }

    inline bool isAudioExtLower(const std::filesystem::path &p)
    {
        std::string ext = p.extension().string();
        for (char &ch : ext)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return ext == ".mp3" || ext == ".flac" || ext == ".wav" || ext == ".ogg";
    }

    inline std::filesystem::path findStageTrackInDir(const std::filesystem::path &dir, const std::string &targetStemLower)
    {
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec))
            return {};
        for (const auto &entry : std::filesystem::directory_iterator(dir, ec))
        {
            if (!entry.is_regular_file(ec))
                continue;
            if (!isAudioExtLower(entry.path()))
                continue;
            std::string stem = entry.path().stem().string();
            for (char &ch : stem)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (stem == targetStemLower)
                return entry.path();
        }
        return {};
    }

    inline std::filesystem::path findStageTrackLocked(int stageId)
    {
        std::vector<std::filesystem::path> dirs;
        const std::filesystem::path primaryMusic = basara::mods::modsRootDir() / "custom_music";
        dirs.push_back(primaryMusic);
        const std::filesystem::path localMusic("mods/custom_music");
        if (localMusic.lexically_normal() != primaryMusic.lexically_normal())
            dirs.push_back(localMusic);
        if (basara::settings::modsEnabled())
        {
            for (const auto &m : basara::mods::listMods())
            {
                if (!m.enabled)
                    continue;
                dirs.push_back(m.dir / "custom_music");
                dirs.push_back(m.dir / "music");
            }
        }

        const std::string stems[2] = {"stage_" + std::to_string(stageId), "battle_default"};
        for (const auto &stem : stems)
        {
            for (const auto &dir : dirs)
            {
                const auto hit = findStageTrackInDir(dir, stem);
                if (!hit.empty())
                    return hit;
            }
        }
        return {};
    }

    inline void scanModPacksLocked(State &s)
    {
        s.modPacks.clear();
        s.modsScanned = true;
        const std::filesystem::path dir("mods");
        if (!std::filesystem::is_directory(dir))
            return;
        for (const auto &entry : std::filesystem::directory_iterator(dir))
        {
            if (entry.is_directory())
                s.modPacks.push_back(entry.path().filename().string());
        }
    }

    inline void scanCustomMusicLocked(State &s)
    {
        s.customTracks.clear();
        s.musicScanned = true;
        const std::filesystem::path dir("mods/custom_music");
        if (!std::filesystem::is_directory(dir))
            return;
        for (const auto &entry : std::filesystem::directory_iterator(dir))
        {
            if (!entry.is_regular_file())
                continue;
            const auto ext = entry.path().extension().string();
            if (ext == ".mp3" || ext == ".MP3" || ext == ".flac" || ext == ".FLAC" ||
                ext == ".wav" || ext == ".WAV" || ext == ".ogg" || ext == ".OGG")
            {
                s.customTracks.push_back(entry.path().filename().string());
            }
        }
    }

    inline void exportSessionReportLocked(State &s)
    {
        std::filesystem::create_directories("04_LOGS");
        const std::filesystem::path outPath("04_LOGS/remaster_session_stats.json");
        std::ofstream out(outPath, std::ios::trunc);
        if (!out)
        {
            s.lastExportMsg = "Failed to write report.";
            return;
        }
        int unlocked = 0;
        for (const auto &a : s.achievements)
            if (a.unlocked)
                ++unlocked;
        out << "{\n"
            << "  \"battles_entered\": " << s.battlesEntered << ",\n"
            << "  \"stage_clears\": " << s.stageClears << ",\n"
            << "  \"achievements_unlocked\": " << unlocked << ",\n"
            << "  \"achievements_total\": " << s.achievements.size() << ",\n"
            << "  \"max_watchdog_gap_ms\": " << s.maxTickGapMs << ",\n"
            << "  \"custom_tracks_found\": " << s.customTracks.size() << ",\n"
            << "  \"randomizer_seed\": " << s.randomizerSeed << "\n"
            << "}\n";
        s.lastExportMsg = "Exported: 04_LOGS/remaster_session_stats.json";
    }

    inline std::string readPresetDisplayName(const std::filesystem::path &iniPath, const std::string &fallback)
    {
        std::ifstream in(iniPath);
        if (!in)
            return fallback;
        std::string line;
        while (std::getline(in, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
                line.pop_back();
            size_t b = 0;
            while (b < line.size() && (line[b] == ' ' || line[b] == '\t'))
                ++b;
            line = line.substr(b);
            if (line.empty())
                continue;
            if (line.rfind("name=", 0) == 0 || line.rfind("name =", 0) == 0)
            {
                const auto eq = line.find('=');
                std::string v = line.substr(eq + 1);
                while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
                if (!v.empty())
                    return v;
            }
            if (line.size() > 2 && line[0] == '#')
            {
                std::string c = line.substr(1);
                while (!c.empty() && (c.front() == ' ' || c.front() == '\t')) c.erase(c.begin());
                std::string cl = c;
                for (char &ch : cl)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (cl.rfind("name:", 0) == 0)
                {
                    std::string v = c.substr(5);
                    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
                    if (!v.empty())
                        return v;
                }
            }
        }
        return fallback;
    }

    inline void scanShaderPresetsLocked(State &s)
    {
        s.shaderPresets.clear();
        s.shaderPresetsScanned = true;
        s.activeShaderPresetIdx = -1;

        std::vector<std::filesystem::path> roots;
        const std::filesystem::path primary = basara::mods::modsRootDir();
        roots.push_back(primary);
        const std::filesystem::path localMods("mods");
        if (localMods.lexically_normal() != primary.lexically_normal())
            roots.push_back(localMods);

        std::set<std::string> seenLower;
        for (const auto &root : roots)
        {
            std::error_code ec;
            if (!std::filesystem::is_directory(root, ec))
                continue;
            for (const auto &entry : std::filesystem::directory_iterator(root, ec))
            {
                if (!entry.is_directory(ec))
                    continue;
                const std::string packName = entry.path().filename().string();
                if (packName.empty() || packName.front() == '.')
                    continue;
                const std::filesystem::path iniPath = entry.path() / "shader.ini";
                if (!std::filesystem::is_regular_file(iniPath, ec))
                    continue;
                std::string key = packName;
                for (char &ch : key)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (!seenLower.insert(key).second)
                    continue;
                ShaderPresetInfo info;
                info.packName = packName;
                info.displayName = readPresetDisplayName(iniPath, packName);
                info.iniPath = iniPath;
                s.shaderPresets.push_back(std::move(info));
            }
        }
        std::sort(s.shaderPresets.begin(), s.shaderPresets.end(), [](const ShaderPresetInfo &a, const ShaderPresetInfo &b) {
            return a.packName < b.packName;
        });
    }

    inline void resetVisualPresetLocked(State &s)
    {
        setV1SunShafts(0);
        setV1AnimeEdge(false);
        setV1CinemaGrade(false);
        setV1PhotoDof(false);
        basara::settings::setShadeBoost(false);
        basara::settings::setBrightness(50);
        basara::settings::setContrast(50);
        basara::settings::setSaturation(50);
        basara::settings::setGamma(50);
        basara::settings::setHdrBloom(false);
        basara::settings::setTonemap(0);
        s.activeShaderPresetIdx = -1;
        s.lastPresetMsg = "Visual presets reset to default.";
    }

    inline bool applyShaderPresetFileLocked(State &s, const std::filesystem::path &iniPath)
    {
        std::ifstream in(iniPath);
        if (!in)
        {
            s.lastPresetMsg = "Preset not found: " + iniPath.string();
            return false;
        }
        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line[0] == '#' || line[0] == ';')
                continue;
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            while (!k.empty() && (k.front() == ' ' || k.front() == '\t')) k.erase(k.begin());
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
            for (char &ch : k)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            const int iv = std::atoi(v.c_str());
            if (k == "sun_shafts") setV1SunShafts(iv);
            else if (k == "anime_edge") setV1AnimeEdge(iv != 0);
            else if (k == "cinema_grade") setV1CinemaGrade(iv != 0);
            else if (k == "photo_dof") setV1PhotoDof(iv != 0);
            else if (k == "colorblind_mode") { setR1ColorblindMode(iv); s.colorblindMode = r1ColorblindMode(); }
            else if (k == "hdr_bloom") basara::settings::setHdrBloom(iv != 0);
            else if (k == "tonemap") basara::settings::setTonemap(iv);
            else if (k == "ssao") basara::settings::setSsao(iv);
            else if (k == "shade_boost") basara::settings::setShadeBoost(iv != 0);
            else if (k == "brightness") basara::settings::setBrightness(iv);
            else if (k == "contrast") basara::settings::setContrast(iv);
            else if (k == "saturation") basara::settings::setSaturation(iv);
            else if (k == "gamma") basara::settings::setGamma(iv);
            else if (k == "post_preset") basara::settings::setPostPreset(iv);
            else if (k == "cas_sharpen") basara::settings::setCasSharpen(static_cast<float>(std::atof(v.c_str())));
        }
        s.lastPresetMsg = "Loaded: " + iniPath.string();
        return true;
    }

    inline bool applyShaderPresetFile(const std::filesystem::path &iniPath)
    {
        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        return applyShaderPresetFileLocked(s, iniPath);
    }

    inline void scanBalanceModsLocked(State &s)
    {
        s.balanceMods.clear();
        s.balanceModsScanned = true;
        s.activeBalanceModIdx = -1;

        std::vector<std::filesystem::path> roots;
        const std::filesystem::path primary = basara::mods::modsRootDir();
        roots.push_back(primary);
        const std::filesystem::path localMods("mods");
        if (localMods.lexically_normal() != primary.lexically_normal())
            roots.push_back(localMods);

        std::set<std::string> seenLower;
        for (const auto &root : roots)
        {
            std::error_code ec;
            if (!std::filesystem::is_directory(root, ec))
                continue;
            for (const auto &entry : std::filesystem::directory_iterator(root, ec))
            {
                if (!entry.is_directory(ec))
                    continue;
                const std::string packName = entry.path().filename().string();
                if (packName.empty() || packName.front() == '.')
                    continue;
                const std::filesystem::path iniPath = entry.path() / "balance.ini";
                if (!std::filesystem::is_regular_file(iniPath, ec))
                    continue;
                std::string key = packName;
                for (char &ch : key)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (!seenLower.insert(key).second)
                    continue;
                BalanceModInfo info;
                info.packName = packName;
                info.displayName = readPresetDisplayName(iniPath, packName);
                info.iniPath = iniPath;
                s.balanceMods.push_back(std::move(info));
            }
        }
        std::sort(s.balanceMods.begin(), s.balanceMods.end(), [](const BalanceModInfo &a, const BalanceModInfo &b) {
            return a.packName < b.packName;
        });
    }

    inline void resetBalanceModLocked(State &s)
    {
        s.balance = BalanceParams{};
        s.activeBalanceModIdx = -1;
        s.lastBalanceMsg = "Balance reset to vanilla.";
    }

    inline bool applyBalanceModFileLocked(State &s, const std::filesystem::path &iniPath)
    {
        std::ifstream in(iniPath);
        if (!in)
        {
            s.lastBalanceMsg = "Balance file not found: " + iniPath.string();
            return false;
        }
        BalanceParams bp;
        bp.active = true;
        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line[0] == '#' || line[0] == ';')
                continue;
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            while (!k.empty() && (k.front() == ' ' || k.front() == '\t')) k.erase(k.begin());
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
            for (char &ch : k)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            const float fv = static_cast<float>(std::atof(v.c_str()));
            if (k == "damage_taken_mult") bp.damageTakenMult = std::clamp(fv, 0.1f, 5.0f);
            else if (k == "basara_gain_mult") bp.basaraGainMult = std::clamp(fv, 0.1f, 5.0f);
            else if (k == "basara_regen_per_sec") bp.basaraRegenPerSec = std::clamp(fv, 0.0f, 500.0f);
            else if (k == "hp_regen_per_sec") bp.hpRegenPerSec = std::clamp(fv, 0.0f, 500.0f);
            else if (k == "drive_orb_start") bp.driveOrbStart = std::clamp(std::atoi(v.c_str()), 0, 3);
        }
        s.balance = bp;
        s.lastBalanceMsg = "Loaded: " + iniPath.string();
        return true;
    }

    inline void rollStageModifierLocked(State &s, uint32_t stageId)
    {
        uint32_t x = s.randomizerSeed ^ (stageId * 0x9E3779B9u);
        if (x == 0u) x = 1u;
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        const uint32_t idx = x % 6u;
        BalanceParams rb;
        rb.active = true;
        switch (idx)
        {
        case 0u: rb.damageTakenMult = 2.0f; rb.basaraGainMult = 2.0f; s.activeRandomizerMod = "Glass Cannon (2x DMG / 2x Basara)"; break;
        case 1u: rb.basaraRegenPerSec = 80.0f; rb.basaraGainMult = 1.5f; s.activeRandomizerMod = "Basara Surge (+80/s / 1.5x Gain)"; break;
        case 2u: rb.damageTakenMult = 0.5f; rb.hpRegenPerSec = 30.0f; s.activeRandomizerMod = "Iron Wall (0.5x DMG / +30 HP/s)"; break;
        case 3u: rb.driveOrbStart = 3; rb.basaraGainMult = 1.35f; s.activeRandomizerMod = "Drive Blitz (3 Orbs / 1.35x Basara)"; break;
        case 4u: rb.damageTakenMult = 1.5f; rb.basaraRegenPerSec = 50.0f; rb.driveOrbStart = 2; s.activeRandomizerMod = "Berserker (1.5x DMG / +50 Basara/s)"; break;
        default: rb.damageTakenMult = 1.35f; rb.hpRegenPerSec = 15.0f; s.activeRandomizerMod = "Survival Grit (1.35x DMG / +15 HP/s)"; break;
        }
        s.randBalance = rb;
        s.lastRandomizedStage = static_cast<int>(stageId);
    }

    inline void tick(uint8_t *rdram, uint32_t rdramBytes)
    {
        if (!rdram || rdramBytes < 0x00600000u)
            return;

        uint32_t pPlayer = 0u;
        std::memcpy(&pPlayer, rdram + 0x0052C960u, 4u);
        const bool inBattle = (pPlayer >= 0x00100000u && static_cast<uint64_t>(pPlayer) + 0xB00ull <= rdramBytes);

        uint32_t clearFlags = 0u;
        std::memcpy(&clearFlags, rdram + 0x00544490u, 4u);
        const bool cleared = (clearFlags & 0x0E000000u) != 0u;

        auto &s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        loadLocked(s);
        const auto now = std::chrono::steady_clock::now();
        float dtSec = 0.0f;
        if (s.lastTickTime.time_since_epoch().count() != 0)
        {
            const double gapMs = std::chrono::duration<double, std::milli>(now - s.lastTickTime).count();
            dtSec = static_cast<float>(std::clamp(gapMs * 0.001, 0.0, 0.1));
            if (gapMs > s.maxTickGapMs && gapMs < 60000.0)
                s.maxTickGapMs = gapMs;
            if (gapMs >= 3000.0 && gapMs < 60000.0)
            {
                ++s.stallCount;
                std::filesystem::create_directories("04_LOGS");
                std::ofstream wlog("04_LOGS/watchdog_stalls.log", std::ios::app);
                if (wlog)
                {
                    wlog << "[watchdog] stall #" << s.stallCount
                         << " gapMs=" << gapMs
                         << " inBattle=" << (inBattle ? 1 : 0) << "\n";
                }
            }
        }
        s.lastTickTime = now;
        bool dirty = false;

        if (inBattle && !s.wasInBattle)
        {
            s.lastBattleHp = 0;
            s.prevTickHp = 0;
            s.prevTickBasara = 0;
            s.hpRegenAccum = 0.0f;
            s.basaraRegenAccum = 0.0f;
            ++s.battlesEntered;
            dirty |= unlockLocked(s, "first_battle");
            dirty = true;
        }

        // Playable NPC / Boss Unlocker (Fase 4 experimental, only when explicitly enabled out of battle)
        if (!inBattle && s.bossOverrideCharId >= 0 && s.bossOverrideCharId < 32)
        {
            const uint16_t overrideId = static_cast<uint16_t>(s.bossOverrideCharId);
            std::memcpy(rdram + 0x0051C1C4u, &overrideId, 2u);
        }

        uint16_t rawStage = 0u;
        std::memcpy(&rawStage, rdram + 0x0051C1ACu, 2u);
        uint32_t stageId = rawStage;
        if (stageId > 78u)
            stageId = basara::settings::liveStageId();

        // Real In-Stage Randomizer modifier roll (Fase 2)
        bool enteringRandomizedStage = false;
        if (s.inStageRandomizer && inBattle && (!s.wasInBattle || static_cast<int>(stageId) != s.lastRandomizedStage) && stageId <= 78u)
        {
            rollStageModifierLocked(s, stageId);
            enteringRandomizedStage = true;
        }
        else if (!inBattle && s.wasInBattle)
        {
            s.lastRandomizedStage = -1;
            s.randBalance = BalanceParams{};
            s.activeRandomizerMod.clear();
        }

        // Auto-match per-stage custom soundtrack (mods/custom_music/stage_<id>.*)
#ifndef _WIN32
        if (s.customTrackPlaying)
        {
            audio_bridge::updateCustomMusic(basara::settings::bgmVolume() * basara::settings::masterVolume());
        }
#endif
        if (s.autoStageMusic)
        {
            if (inBattle && (!s.wasInBattle || static_cast<int>(stageId) != s.lastAutoMusicStage) && stageId <= 78u)
            {
                const auto trackPath = findStageTrackLocked(static_cast<int>(stageId));
                if (!trackPath.empty())
                {
                    playCustomTrackPathLocked(s, trackPath, trackPath.filename().string(), -1);
                    s.lastAutoMusicStage = static_cast<int>(stageId);
                }
            }
            else if (!inBattle && s.wasInBattle && s.lastAutoMusicStage >= 0)
            {
                stopCustomTrackLocked(s);
                s.lastAutoMusicStage = -1;
            }
        }
        const bool justEnteredBattle = (inBattle && !s.wasInBattle);
        s.wasInBattle = inBattle;

        if (inBattle)
        {
            constexpr uint32_t kCamCtrl = 0x004BC540u;
            if (s.photoMode)
            {
                if (!s.photoCapturedBase)
                {
                    std::memcpy(s.photoBaseEye, rdram + kCamCtrl + 0xAD0u, 12u);
                    std::memcpy(s.photoBaseTgt, rdram + kCamCtrl + 0xAF0u, 12u);
                    s.photoCapturedBase = true;
                }
                const float eye[3] = {
                    s.photoBaseEye[0] + s.photoOffX,
                    s.photoBaseEye[1] + s.photoOffY,
                    s.photoBaseEye[2] + s.photoOffZ,
                };
                std::memcpy(rdram + kCamCtrl + 0xAD0u, eye, 12u);
                std::memcpy(rdram + kCamCtrl + 0xAE0u, eye, 12u);
                std::memcpy(rdram + kCamCtrl + 0xAF0u, s.photoBaseTgt, 12u);
                std::memcpy(rdram + kCamCtrl + 0xB00u, s.photoBaseTgt, 12u);
            }
            else
            {
                s.photoCapturedBase = false;
            }

            int32_t hp = 0, maxHp = 0, basara = 0, maxBasara = 0;
            std::memcpy(&hp, rdram + pPlayer + 0x4F8u, 4u);
            std::memcpy(&maxHp, rdram + pPlayer + 0x564u, 4u);
            std::memcpy(&basara, rdram + pPlayer + 0x9B4u, 4u);
            std::memcpy(&maxBasara, rdram + pPlayer + 0x9BCu, 4u);
            uint8_t orbs = rdram[pPlayer + 0xA3Du];

            // Combine Balance Mod + Real In-Stage Randomizer modifiers safely
            const bool anyBal = s.balance.active || (s.inStageRandomizer && s.randBalance.active);
            if (anyBal)
            {
                const float dmgMult = (s.balance.active ? s.balance.damageTakenMult : 1.0f) *
                                      ((s.inStageRandomizer && s.randBalance.active) ? s.randBalance.damageTakenMult : 1.0f);
                const float basMult = (s.balance.active ? s.balance.basaraGainMult : 1.0f) *
                                      ((s.inStageRandomizer && s.randBalance.active) ? s.randBalance.basaraGainMult : 1.0f);
                const float basRegen = (s.balance.active ? s.balance.basaraRegenPerSec : 0.0f) +
                                       ((s.inStageRandomizer && s.randBalance.active) ? s.randBalance.basaraRegenPerSec : 0.0f);
                const float hpRegen = (s.balance.active ? s.balance.hpRegenPerSec : 0.0f) +
                                      ((s.inStageRandomizer && s.randBalance.active) ? s.randBalance.hpRegenPerSec : 0.0f);
                const int orbStart = std::max(s.balance.active ? s.balance.driveOrbStart : 0,
                                              (s.inStageRandomizer && s.randBalance.active) ? s.randBalance.driveOrbStart : 0);

                if ((justEnteredBattle || enteringRandomizedStage) && orbStart > 0 && orbs < static_cast<uint8_t>(orbStart))
                {
                    orbs = static_cast<uint8_t>(std::min(orbStart, 3));
                    rdram[pPlayer + 0xA3Du] = orbs;
                }
                if (maxHp > 0 && maxHp <= 300000 && s.prevTickHp > 0 && hp < s.prevTickHp && std::fabs(dmgMult - 1.0f) > 0.01f)
                {
                    const int32_t lost = s.prevTickHp - hp;
                    const int32_t scaledLost = static_cast<int32_t>(std::lround(lost * dmgMult));
                    const int32_t newHp = std::clamp(s.prevTickHp - scaledLost, 0, maxHp);
                    if (newHp != hp)
                    {
                        hp = newHp;
                        std::memcpy(rdram + pPlayer + 0x4F8u, &hp, 4u);
                    }
                }
                if (maxBasara > 0 && maxBasara <= 300000 && s.prevTickBasara >= 0 && basara > s.prevTickBasara && std::fabs(basMult - 1.0f) > 0.01f)
                {
                    const int32_t gained = basara - s.prevTickBasara;
                    const int32_t scaledGain = static_cast<int32_t>(std::lround(gained * basMult));
                    const int32_t newBas = std::clamp(s.prevTickBasara + scaledGain, 0, maxBasara);
                    if (newBas != basara)
                    {
                        basara = newBas;
                        std::memcpy(rdram + pPlayer + 0x9B4u, &basara, 4u);
                    }
                }
                if (maxBasara > 0 && maxBasara <= 300000 && basRegen > 0.0f && basara < maxBasara && dtSec > 0.0f)
                {
                    s.basaraRegenAccum += basRegen * dtSec;
                    if (s.basaraRegenAccum >= 1.0f)
                    {
                        const int32_t addB = static_cast<int32_t>(s.basaraRegenAccum);
                        s.basaraRegenAccum -= static_cast<float>(addB);
                        basara = std::min(maxBasara, basara + addB);
                        std::memcpy(rdram + pPlayer + 0x9B4u, &basara, 4u);
                    }
                }
                if (maxHp > 0 && maxHp <= 300000 && hpRegen > 0.0f && !s.oneHitMode && !s.noHealingMode && hp > 0 && hp < maxHp && dtSec > 0.0f)
                {
                    s.hpRegenAccum += hpRegen * dtSec;
                    if (s.hpRegenAccum >= 1.0f)
                    {
                        const int32_t addH = static_cast<int32_t>(s.hpRegenAccum);
                        s.hpRegenAccum -= static_cast<float>(addH);
                        hp = std::min(maxHp, hp + addH);
                        std::memcpy(rdram + pPlayer + 0x4F8u, &hp, 4u);
                    }
                }
            }
            s.prevTickHp = hp;
            s.prevTickBasara = basara;

            if (s.oneHitMode && hp > 1 && hp <= 300000)
            {
                const int32_t one = 1;
                std::memcpy(rdram + pPlayer + 0x4F8u, &one, 4u);
                hp = 1;
            }
            if (s.noHealingMode && hp > 0 && hp <= 300000)
            {
                if (s.lastBattleHp > 0 && hp > s.lastBattleHp)
                {
                    std::memcpy(rdram + pPlayer + 0x4F8u, &s.lastBattleHp, 4u);
                    hp = s.lastBattleHp;
                }
                else
                {
                    s.lastBattleHp = hp;
                }
            }
            else if (!inBattle)
            {
                s.lastBattleHp = 0;
            }
            if (maxBasara > 0 && basara >= maxBasara)
                dirty |= unlockLocked(s, "full_basara");
            if (orbs >= 3u)
                dirty |= unlockLocked(s, "drive_ready");

            // Dynamic Camera Punch when Basara Art or Sengoku Drive fires.
            const uint8_t driveActive = rdram[pPlayer + 0xA3Fu];
            if (s.cameraPunchEnabled && !s.photoMode)
            {
                const bool basaraFired = (maxBasara > 0 && s.lastBasara >= maxBasara * 8 / 10 && basara < s.lastBasara / 2);
                const bool driveFired = (driveActive > 0u && s.lastDriveActive == 0u);
                if (basaraFired || driveFired)
                {
                    s.punchRemainingSec = 0.35f;
                    constexpr uint32_t kCamCtrl = 0x004BC540u;
                    float eye[3] = {0.0f, 0.0f, 0.0f};
                    std::memcpy(eye, rdram + kCamCtrl + 0xAD0u, 12u);
                    eye[1] -= 3.5f;
                    std::memcpy(rdram + kCamCtrl + 0xAD0u, eye, 12u);
                    std::memcpy(rdram + kCamCtrl + 0xAE0u, eye, 12u);
                }
            }
            s.lastBasara = basara;
            s.lastDriveActive = driveActive;
        }

        if (cleared && !s.wasCleared)
        {
            ++s.stageClears;
            if (s.bossRushActive)
                ++s.bossRushClears;
            dirty |= unlockLocked(s, "first_clear");
            if (s.stageClears >= 5u)
                dirty |= unlockLocked(s, "clears_5");
            if (s.stageClears >= 15u)
                dirty |= unlockLocked(s, "clears_15");
            if (s.oneHitMode)
                dirty |= unlockLocked(s, "one_hit_clear");
            const double runSec = s.timerRunning
                ? s.elapsedSec + std::chrono::duration<double>(std::chrono::steady_clock::now() - s.timerStart).count()
                : s.elapsedSec;
            if (runSec > 1.0 && runSec < 180.0)
                dirty |= unlockLocked(s, "speedrunner");
            dirty = true;
        }
        s.wasCleared = cleared;

        if (dirty)
            saveLocked(s);
    }
} // namespace basara::remaster
