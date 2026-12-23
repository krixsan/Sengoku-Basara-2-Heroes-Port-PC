#pragma once

#include "runtime/basara_settings.h"
#include "runtime/mod_loader.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace basara::subtitles
{
    struct SubtitleEntry
    {
        std::string speaker;
        std::string text;
        float durationSec = 0.0f;
    };

    struct MovieCue
    {
        float startSec = 0.0f;
        float endSec = 0.0f;
        std::string speaker;
        std::string text;
    };

    struct ActiveSubtitle
    {
        std::string speaker;
        std::string text;
        bool valid = false;
    };

    struct RecentClipInfo
    {
        std::string key;
        uint32_t byteSize = 0u;
        bool matched = false;
    };

    struct SubtitleState
    {
        std::mutex mutex;
        int loadedLang = -1;
        uint64_t loadedModsSeq = UINT64_MAX;
        std::unordered_map<std::string, SubtitleEntry> catalog;
        std::unordered_map<std::string, std::vector<MovieCue>> movieCues;
        std::string activeSpeaker;
        std::string activeText;
        std::chrono::steady_clock::time_point activeUntil{};
        std::string activeMovieKey;
        float activeMovieSec = -1.0f;
        uint32_t lastLoggedMovieBucket = UINT32_MAX;
        std::atomic<bool> moviePlaying{false};
        std::deque<RecentClipInfo> recent;
        uint32_t prevPlayerPtr = 0u;
        uint32_t lastAnnouncedStage = 0xFFFFFFFFu;
    };

    inline SubtitleState &state()
    {
        static SubtitleState s;
        return s;
    }

    inline std::string stageTitle(uint32_t stageId, bool indonesian)
    {
        switch (stageId)
        {
        case 0:  return indonesian ? "Penembusan Kastil Hasedo" : "Hasedo Castle Breakthrough";
        case 1:  return indonesian ? "Pemberontakan Ujung Utara" : "Northernmost Uprising";
        case 2:  return indonesian ? "Serangan Mendadak Odawara" : "Odawara Surprise Attack";
        case 3:  return indonesian ? "Gulungan Ninja Kasugayama" : "Kasugayama Ninja Scrolls";
        case 4:  return indonesian ? "Pendaratan Kastil Takamatsu" : "Takamatsu Castle Landing";
        case 5:  return indonesian ? "Pertempuran Membara Ujung Selatan" : "Southernmost Scorching Battle";
        case 6:  return indonesian ? "Formasi Pertempuran Yamazaki" : "Yamazaki Formation Battle";
        case 7:  return indonesian ? "Pertempuran Laut Setouchi" : "Setouchi Naval Battle";
        case 8:  return indonesian ? "Pengejaran Sengit Kastil Hasedo" : "Hasedo Castle Fierce Pursuit";
        case 9:  return indonesian ? "Takdir! Pertempuran Kawanakajima" : "Destiny! Kawanakajima";
        case 10: return indonesian ? "Pertempuran Bayangan Okehazama" : "Okehazama Decoy Battle";
        case 11: return indonesian ? "Serang Bertahan Mikatagahara" : "Mikatagahara Offense & Defense";
        case 12: return indonesian ? "Serbuan Kavaleri Nagashino" : "Nagashino Cavalry Charge";
        case 13: return indonesian ? "Pengepungan Osaka: Musim Dingin" : "Siege of Osaka: Winter";
        case 14: return indonesian ? "Pertempuran Senapan Nagashino" : "Nagashino Gunfire Battle";
        case 15: return indonesian ? "Duel Biru & Merah" : "Azure & Crimson Duel";
        case 16: return indonesian ? "Kavaleri Berat Shikoku" : "Shikoku Heavy Cavalry";
        case 17: return indonesian ? "Festival Tawuran Kyoto" : "Kyoto Brawl Festival";
        case 18: return indonesian ? "Pertarungan Keluarga Maeda" : "Maeda Clan Civil Skirmish";
        case 19: return indonesian ? "Serangan Balik Mikatagahara" : "Mikatagahara Counterattack";
        case 20: return indonesian ? "Pengusiran Sekte Xavi" : "Banish Xavism!";
        case 21: return indonesian ? "Rencana Kabur Kastil Xavi" : "Xavi Castle Escape Plan";
        case 22: return indonesian ? "Penyusupan Odawara" : "Odawara Infiltration";
        case 23: return indonesian ? "Pertempuran Itsukushima" : "Battle of Itsukushima";
        case 24: return indonesian ? "Pertempuran Kawanakajima" : "Battle of Kawanakajima";
        case 25: return indonesian ? "Pertempuran Sekigahara" : "Battle of Sekigahara";
        case 26: return indonesian ? "Pengepungan Osaka: Musim Panas" : "Siege of Osaka: Summer";
        case 27: return indonesian ? "Pertempuran Puncak Kastil Azuchi" : "Azuchi Summit Battle";
        case 28: return indonesian ? "Pertempuran Shizugatake" : "Battle of Shizugatake";
        case 29: return indonesian ? "Pertempuran Tepi Danau Shizugatake" : "Shizugatake Lakeside Battle";
        case 30: return indonesian ? "Penyerbuan Anegawa" : "Anegawa Rampage";
        case 31: return indonesian ? "Pertahanan Desa" : "Village Defense";
        case 32: return indonesian ? "Formasi Naga Kembar Suriagehara" : "Suriagehara Twin Dragons";
        case 33: return indonesian ? "Perebutan Kembali Itsukushima" : "Recapture of Itsukushima";
        case 34: return indonesian ? "Penyeberangan Sungai Kawanakajima" : "Kawanakajima River Crossing";
        case 35: return indonesian ? "Serangan Kilat Kastil Ueda" : "Ueda Castle Blitz";
        case 36: return indonesian ? "Serangan Keluar Kastil Ueda" : "Ueda Castle Sortie";
        case 37: return indonesian ? "Membara! Kastil Ueda" : "Hot-Blooded! Ueda Castle";
        case 38: return indonesian ? "Pertempuran Kastil Inabayama" : "Battle of Inabayama Castle";
        case 39: return indonesian ? "Siasat Inabayama" : "Inabayama Stratagem";
        case 40: return indonesian ? "Pertarungan Terakhir Honno-ji" : "Honno-ji Final Showdown";
        case 41: return indonesian ? "Peristiwa Honno-ji" : "Incident at Honno-ji";
        case 42: return indonesian ? "Penyusupan Honno-ji" : "Honno-ji Intrusion";
        case 43: return indonesian ? "Misi Pembunuhan Honno-ji" : "Honno-ji Assassination";
        case 44: return indonesian ? "Duel di Pulau Ganryu" : "Duel at Ganryu Island";
        case 45: return indonesian ? "Legenda Emas Honganji" : "Honganji Gold Legend";
        case 46: return indonesian ? "Kawanakajima: Bumi" : "Kawanakajima: Earth";
        case 47: return indonesian ? "Kawanakajima: Langit" : "Kawanakajima: Heaven";
        case 48: return indonesian ? "Turnamen Akbar" : "Grand Tournament";
        case 49: return indonesian ? "Pertempuran Jembatan Hitotori" : "Battle of Hitotoribashi";
        case 50: return indonesian ? "Terobosan Garis Depan Takeda" : "Takeda Front Breakthrough";
        case 51: return indonesian ? "Duel Naga Kembar" : "Duel of the Twin Dragons";
        case 52: return indonesian ? "Pertempuran Badai Hasedo" : "Hasedo Storm Battle";
        case 53: return indonesian ? "Kebakaran Kuil Daibutsu" : "Daibutsuden Inferno";
        case 54: return indonesian ? "Pengusiran Iblis Anegawa" : "Anegawa Exorcism";
        case 55: return indonesian ? "Pertempuran Sungai Tedori" : "Battle of Tedorigawa";
        case 56: return indonesian ? "Pemberontakan Ujung Utara" : "Northernmost Uprising";
        case 57: return indonesian ? "Pertempuran Takdir Honno-ji" : "Honno-ji Fateful Battle";
        case 58: return indonesian ? "Hukuman Anegawa" : "Anegawa Judgment";
        case 59: return indonesian ? "Pertempuran Komaki-Nagakute" : "Battle of Komaki-Nagakute";
        case 60: return indonesian ? "Pengawalan Petani" : "Peasant Escort";
        case 61: return indonesian ? "Aliansi Biru & Merah" : "Azure & Crimson Alliance";
        case 62: return indonesian ? "Membara! Dojo Takeda I" : "Hot-Blooded! Takeda Dojo I";
        case 63: return indonesian ? "Membara! Dojo Takeda II" : "Hot-Blooded! Takeda Dojo II";
        case 64: return indonesian ? "Membara! Dojo Takeda III" : "Hot-Blooded! Takeda Dojo III";
        case 65: return indonesian ? "Pelemahan Yamazaki" : "Yamazaki Attrition";
        case 66: return indonesian ? "Pemusnahan Gunung Tenno" : "Mt. Tenno Annihilation";
        case 67: return indonesian ? "Turnamen Akbar" : "Grand Tournament";
        case 68: return indonesian ? "Pukul Daruma" : "Daruma Smash";
        case 69: return indonesian ? "Pertandingan Kombo Maksimal" : "Max Combo Match";
        case 70: return indonesian ? "Sehati Sejiwa" : "One Mind & Body";
        case 71: return indonesian ? "Pembasmian Pasukan" : "Army Annihilation";
        case 72: return indonesian ? "Perebutan Jiwa Super II" : "Superhuman Soul Scramble II";
        case 73: return indonesian ? "Pertempuran Bertahan Hidup" : "Survival Battle";
        case 74: return indonesian ? "Perebutan Jiwa Super" : "Superhuman Soul Scramble";
        case 75: return indonesian ? "Turnamen Akbar Ekstrem" : "Extreme Grand Tournament";
        case 77: return indonesian ? "Penentuan Terkuat" : "Strongest Showdown";
        case 78: return indonesian ? "Penghadangan Pasukan Matsunaga" : "Intercept Matsunaga's Forces";
        default:
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "Stage %u", stageId);
            return std::string(buf);
        }
        }
    }

    inline std::string charName(uint32_t charId)
    {
        static constexpr const char *kNames[32] = {
            "Maeda Toshiie", "Date Masamune", "Sanada Yukimura", "Oda Nobunaga",
            "Nohime", "Takeda Shingen", "Uesugi Kenshin", "Mori Ranmaru",
            "Itsuki", "Sarutobi Sasuke", "Akechi Mitsuhide", "Xavi",
            "Shimazu Yoshihiro", "Honda Tadakatsu", "Matsu", "Kasuga",
            "Hojo Ujimasa", "Mori Motonari", "Tokugawa Ieyasu", "Chosokabe Motochika",
            "Imagawa Yoshimoto", "Busho", "Maeda Keiji", "Toyotomi Hideyoshi",
            "Takenaka Hanbei", "Miyamoto Musashi", "Katakura Kojuro", "Azai Nagamasa",
            "Oichi", "Honganji Kennyo", "Fuma Kotaro", "Matsunaga Hisahide"
        };
        if (charId < 32u)
            return kNames[charId];
        return "Busho";
    }

    inline bool skipWs(const std::string &s, size_t &i)
    {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
            ++i;
        return i < s.size();
    }

    inline bool parseJsonString(const std::string &s, size_t &i, std::string &out)
    {
        out.clear();
        if (!skipWs(s, i) || s[i] != '"')
            return false;
        ++i;
        while (i < s.size())
        {
            const char c = s[i++];
            if (c == '"')
                return true;
            if (c == '\\' && i < s.size())
            {
                const char esc = s[i++];
                switch (esc)
                {
                case 'n': out.push_back('\n'); break;
                case 'r': break;
                case 't': out.push_back(' '); break;
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                default: out.push_back(esc); break;
                }
            }
            else
            {
                out.push_back(c);
            }
        }
        return false;
    }

    inline void parseSubtitleObject(const std::string &s,
                                    size_t &i,
                                    SubtitleEntry &entry,
                                    float &startSec,
                                    float &endSec)
    {
        ++i; // consume '{'
        startSec = 0.0f;
        endSec = 0.0f;
        while (skipWs(s, i))
        {
            if (s[i] == '}') { ++i; break; }
            if (s[i] == ',') { ++i; continue; }
            std::string fkey;
            if (!parseJsonString(s, i, fkey))
                break;
            if (!skipWs(s, i) || s[i] != ':')
                break;
            ++i;
            if (!skipWs(s, i))
                break;
            if (s[i] == '"')
            {
                std::string fval;
                parseJsonString(s, i, fval);
                if (fkey == "speaker") entry.speaker = std::move(fval);
                else if (fkey == "text") entry.text = std::move(fval);
            }
            else
            {
                const size_t numStart = i;
                while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != '\n')
                    ++i;
                const float val = static_cast<float>(std::atof(s.substr(numStart, i - numStart).c_str()));
                if (fkey == "duration") entry.durationSec = val;
                else if (fkey == "start") startSec = val;
                else if (fkey == "end") endSec = val;
            }
        }
    }

    inline void loadJsonCatalogFile(const std::filesystem::path &path,
                                    std::unordered_map<std::string, SubtitleEntry> &outMap,
                                    std::unordered_map<std::string, std::vector<MovieCue>> *outMovieCues = nullptr)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open())
            return;
        std::ostringstream ss;
        ss << in.rdbuf();
        const std::string s = ss.str();
        size_t i = 0u;
        if (!skipWs(s, i) || s[i] != '{')
            return;
        ++i;
        while (skipWs(s, i))
        {
            if (s[i] == '}')
                break;
            if (s[i] == ',') { ++i; continue; }
            std::string key;
            if (!parseJsonString(s, i, key))
                break;
            if (!skipWs(s, i) || s[i] != ':')
                break;
            ++i;
            if (!skipWs(s, i))
                break;
            if (s[i] == '{')
            {
                SubtitleEntry entry;
                float dummyStart = 0.0f, dummyEnd = 0.0f;
                parseSubtitleObject(s, i, entry, dummyStart, dummyEnd);
                if (!key.empty() && key[0] != '_' && !entry.text.empty())
                    outMap[key] = std::move(entry);
            }
            else if (s[i] == '[')
            {
                ++i;
                std::vector<MovieCue> cues;
                while (skipWs(s, i))
                {
                    if (s[i] == ']') { ++i; break; }
                    if (s[i] == ',') { ++i; continue; }
                    if (s[i] == '{')
                    {
                        SubtitleEntry entry;
                        float t0 = 0.0f, t1 = 0.0f;
                        parseSubtitleObject(s, i, entry, t0, t1);
                        if (t1 > t0 && !entry.text.empty())
                        {
                            cues.push_back(MovieCue{t0, t1, std::move(entry.speaker), std::move(entry.text)});
                        }
                    }
                    else
                    {
                        ++i;
                    }
                }
                if (outMovieCues && !key.empty() && key[0] != '_' && !cues.empty())
                    (*outMovieCues)[key] = std::move(cues);
            }
            else if (s[i] == '"')
            {
                std::string dummy;
                parseJsonString(s, i, dummy);
            }
            else
            {
                while (i < s.size() && s[i] != ',' && s[i] != '}')
                    ++i;
            }
        }
    }

    inline std::filesystem::path subtitlesBaseDir()
    {
        if (const char *envDir = std::getenv("BASARA_TRANSLATIONS_DIR"); envDir && *envDir)
            return std::filesystem::path(envDir) / "subtitles";
        const std::filesystem::path ini = basara::settings::iniPath();
        return basara::recomp_launcher::resolveBundledSubdir(
            std::filesystem::path("translations") / "subtitles",
            ini.has_parent_path() ? ini.parent_path() : std::filesystem::path());
    }

    inline void ensureCatalogLoadedLocked(SubtitleState &st, int lang)
    {
        const uint64_t modSeq = basara::settings::modsReloadSeq();
        if (st.loadedLang == lang && st.loadedModsSeq == modSeq)
            return;
        st.loadedLang = lang;
        st.loadedModsSeq = modSeq;
        st.catalog.clear();
        st.movieCues.clear();
        if (lang == 0)
            return;

        const char *code = (lang == 1) ? "id" : "en";
        loadJsonCatalogFile(subtitlesBaseDir() / (std::string(code) + ".json"), st.catalog, &st.movieCues);
        if (basara::settings::modsEnabled())
        {
            const auto mods = basara::mods::listMods();
            for (auto it = mods.rbegin(); it != mods.rend(); ++it)
            {
                const auto &m = *it;
                if (!m.enabled)
                    continue;
                const std::string spec = basara::mods::lowerCopy(basara::mods::trimCopy(m.language));
                const bool isCustomLang = (!spec.empty() && spec != "*" && spec != "all" && spec != "en" && spec != "id");
                std::error_code ec;
                const char *targetCode = nullptr;
                if (basara::mods::modMatchesLanguage(m, code))
                    targetCode = code;
                else if (isCustomLang)
                    targetCode = spec.c_str();
                if (!targetCode)
                    continue;

                const std::string fn = std::string(targetCode) + ".json";
                const std::filesystem::path candidates[] = {
                    m.dir / "translations" / "subtitles" / fn,
                    m.dir / "translations" / fn,
                    m.dir / "translations" / "subtitles" / "custom.json",
                    m.dir / "translations" / "subtitles" / "override.json",
                };
                for (const auto &cp : candidates)
                {
                    ec.clear();
                    if (std::filesystem::is_regular_file(cp, ec))
                        loadJsonCatalogFile(cp, st.catalog, &st.movieCues);
                }
            }
        }
    }

    inline std::string makeClipKey(const std::filesystem::path &afsPath, uint32_t fid)
    {
        std::string stem = afsPath.stem().string();
        for (char &ch : stem)
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        return stem + ":" + std::to_string(fid);
    }

    inline void pushSubtitleLocked(SubtitleState &st, const std::string &speaker, const std::string &text, float durSec)
    {
        st.activeSpeaker = speaker;
        st.activeText = text;
        const int ms = static_cast<int>(std::clamp(durSec, 1.5f, 10.0f) * 1000.0f);
        st.activeUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    }

    inline void notifyClipPlayed(const std::filesystem::path &afsPath, uint32_t fid, uint32_t byteSize)
    {
        const int lang = basara::settings::subtitleLang();
        const bool logClips = basara::settings::logAudioClips();
        if (lang == 0 && !logClips)
            return;

        const std::string key = makeClipKey(afsPath, fid);

        bool matched = false;
        {
            auto &st = state();
            std::lock_guard<std::mutex> lock(st.mutex);
            ensureCatalogLoadedLocked(st, lang);
            auto it = st.catalog.find(key);
            if (it != st.catalog.end())
            {
                matched = true;
                float dur = it->second.durationSec;
                if (dur <= 0.1f)
                    dur = std::clamp(static_cast<float>(byteSize) / 18000.0f, 2.2f, 7.5f);
                pushSubtitleLocked(st, it->second.speaker, it->second.text, dur);
            }
            st.recent.push_front(RecentClipInfo{key, byteSize, matched});
            if (st.recent.size() > 16u)
                st.recent.pop_back();
        }
        if (logClips)
        {
            std::fprintf(stderr, "[basara-sub] clip=\"%s\" bytes=%u matched=%d\n",
                         key.c_str(), byteSize, matched ? 1 : 0);
        }
    }

    inline void pollBattleIntro(const uint8_t *rdram)
    {
        const int lang = basara::settings::subtitleLang();
        if (lang == 0 || !rdram)
            return;
        uint32_t pPlayer = 0u;
        std::memcpy(&pPlayer, rdram + 0x0052C960u, 4u);
        auto &st = state();
        std::lock_guard<std::mutex> lock(st.mutex);
        ensureCatalogLoadedLocked(st, lang);
        if (pPlayer != 0u && st.prevPlayerPtr == 0u)
        {
            uint16_t rawStage = 0u;
            uint16_t rawChar = 0u;
            std::memcpy(&rawStage, rdram + 0x0051C1ACu, 2u);
            std::memcpy(&rawChar, rdram + 0x0051C1C4u, 2u);
            const uint32_t stageId = rawStage;
            const uint32_t charId = rawChar;
            const std::string stKey = "STAGE:" + std::to_string(stageId);
            auto it = st.catalog.find(stKey);
            if (it != st.catalog.end())
            {
                pushSubtitleLocked(st, it->second.speaker, it->second.text,
                                   it->second.durationSec > 0.1f ? it->second.durationSec : 4.0f);
            }
            else if (stageId <= 78u && stageId != 76u)
            {
                const bool isId = (lang == 1);
                const std::string sp = charName(charId);
                const std::string tx = isId
                                           ? ("Memasuki Pertempuran: " + stageTitle(stageId, true))
                                           : ("Entering Battle: " + stageTitle(stageId, false));
                pushSubtitleLocked(st, sp, tx, 3.8f);
            }
        }
        st.prevPlayerPtr = pPlayer;
    }

    inline void notifyMovieStarted(const std::filesystem::path &afsPath, uint32_t fid, uint32_t byteSize)
    {
        const int lang = basara::settings::subtitleLang();
        const bool logClips = basara::settings::logAudioClips();
        const std::string key = makeClipKey(afsPath, fid);
        size_t cueCount = 0u;
        bool hasSingle = false;
        {
            auto &st = state();
            std::lock_guard<std::mutex> lock(st.mutex);
            st.moviePlaying.store(true, std::memory_order_relaxed);
            if (lang == 0 && !logClips)
            {
                st.activeMovieKey.clear();
                st.activeMovieSec = -1.0f;
                return;
            }
            ensureCatalogLoadedLocked(st, lang);
            st.activeMovieKey = key;
            st.activeMovieSec = 0.0f;
            st.lastLoggedMovieBucket = UINT32_MAX;
            auto mit = st.movieCues.find(key);
            if (mit != st.movieCues.end())
            {
                cueCount = mit->second.size();
            }
            else
            {
                auto it = st.catalog.find(key);
                if (it != st.catalog.end())
                {
                    hasSingle = true;
                    const float dur = (it->second.durationSec > 0.1f) ? it->second.durationSec : 5.0f;
                    pushSubtitleLocked(st, it->second.speaker, it->second.text, dur);
                }
            }
            st.moviePlaying.store(true, std::memory_order_relaxed);
            st.recent.push_front(RecentClipInfo{key, byteSize, (cueCount > 0u) || hasSingle});
            if (st.recent.size() > 16u)
                st.recent.pop_back();
        }
        if (logClips)
        {
            std::fprintf(stderr, "[basara-sub] movie_start=\"%s\" bytes=%u cues=%zu single=%d\n",
                         key.c_str(), byteSize, cueCount, hasSingle ? 1 : 0);
        }
    }

    inline void updateMovieFrame(uint32_t frameNum, uint32_t bufAddr)
    {
        auto &st = state();
        if (!st.moviePlaying.load(std::memory_order_relaxed) || bufAddr == 0u)
            return;
        const float sec = static_cast<float>(frameNum) / 29.97f;
        std::string loggedKey;
        bool doLog = false;
        {
            std::lock_guard<std::mutex> lock(st.mutex);
            if (st.activeMovieKey.empty())
                return;
            st.activeMovieSec = sec;
            if (basara::settings::logAudioClips())
            {
                const uint32_t bucket = static_cast<uint32_t>(sec / 5.0f);
                if (bucket != st.lastLoggedMovieBucket)
                {
                    st.lastLoggedMovieBucket = bucket;
                    loggedKey = st.activeMovieKey;
                    doLog = true;
                }
            }
        }
        if (doLog)
        {
            std::fprintf(stderr, "[basara-sub] movie=\"%s\" frame=%u sec=%.2f\n",
                         loggedKey.c_str(), frameNum, sec);
        }
    }

    inline void notifyMovieStopped()
    {
        auto &st = state();
        if (!st.moviePlaying.load(std::memory_order_relaxed))
            return;
        std::lock_guard<std::mutex> lock(st.mutex);
        st.activeMovieKey.clear();
        st.activeMovieSec = -1.0f;
        st.moviePlaying.store(false, std::memory_order_relaxed);
    }

    inline bool isMoviePlaying()
    {
        return state().moviePlaying.load(std::memory_order_relaxed);
    }

    inline ActiveSubtitle currentActive()
    {
        ActiveSubtitle out;
        if (basara::settings::subtitleLang() == 0)
            return out;
        auto &st = state();
        std::lock_guard<std::mutex> lock(st.mutex);
        if (!st.activeMovieKey.empty() && st.activeMovieSec >= 0.0f)
        {
            auto mit = st.movieCues.find(st.activeMovieKey);
            if (mit != st.movieCues.end())
            {
                for (const auto &cue : mit->second)
                {
                    if (st.activeMovieSec >= cue.startSec && st.activeMovieSec < cue.endSec)
                    {
                        out.speaker = cue.speaker;
                        out.text = cue.text;
                        out.valid = true;
                        return out;
                    }
                }
                return out;
            }
        }
        if (!st.activeText.empty() && std::chrono::steady_clock::now() < st.activeUntil)
        {
            out.speaker = st.activeSpeaker;
            out.text = st.activeText;
            out.valid = true;
        }
        return out;
    }

    inline std::vector<RecentClipInfo> recentClips()
    {
        auto &st = state();
        std::lock_guard<std::mutex> lock(st.mutex);
        return std::vector<RecentClipInfo>(st.recent.begin(), st.recent.end());
    }
} // namespace basara::subtitles
