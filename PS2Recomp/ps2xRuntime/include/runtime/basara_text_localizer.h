#pragma once

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/basara_settings.h"
#include "runtime/basara_text_bridge.h"
#include "runtime/mod_loader.h"
#include "runtime/text_overlay.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace basara::localizer
{
    namespace detail
    {
        struct MsgTableRef
        {
            uint32_t fid = 0xFFFFFFFFu;
            uint32_t tbl = 0u;
            uint64_t hdrSig = 0u;
            bool valid = false;
        };

        struct State
        {
            std::mutex mutex;
            bool staticLoaded = false;
            int loadedLang = -1;
            uint64_t loadedModsSeq = UINT64_MAX;

            std::vector<std::string> unitIds;
            std::vector<std::string> idxToText;
            std::unordered_map<std::string, uint32_t> unitIdToIdx;
            std::unordered_map<uint64_t, uint32_t> refToUnitIdx;
            std::unordered_map<uint64_t, uint32_t> hashToFidTbl;
            std::unordered_map<uint32_t, uint32_t> battleBaseFid[2];

            std::unordered_map<uint32_t, uint32_t> mgrToFid;
            std::unordered_map<uint32_t, MsgTableRef> bufToFidTbl;
            std::unordered_set<uint64_t> loggedUntranslated;
            uint32_t loggedCount = 0u;
        };

        inline State &state()
        {
            static State s;
            return s;
        }

        inline uint64_t packRefKey(uint32_t fid, uint32_t tbl, uint32_t recIdx) noexcept
        {
            return (static_cast<uint64_t>(fid & 0xFFFFu) << 24) |
                   (static_cast<uint64_t>(tbl & 0xFu) << 20) |
                   static_cast<uint64_t>(recIdx & 0xFFFFFu);
        }

        inline uint32_t readU32(const uint8_t *rdram, uint32_t addr) noexcept
        {
            if (!rdram || addr == 0u)
                return 0u;
            const uint8_t *ptr = getConstMemPtr(rdram, addr);
            if (!ptr)
                return 0u;
            uint32_t offset = 0u;
            bool scratch = false;
            if (!ps2ResolveGuestPointer(addr, offset, scratch))
                return 0u;
            const uint32_t limit = scratch ? PS2_SCRATCHPAD_SIZE : PS2_RAM_SIZE;
            if (static_cast<uint64_t>(offset) + 4ull > static_cast<uint64_t>(limit))
                return 0u;
            uint32_t v = 0u;
            std::memcpy(&v, ptr, 4);
            return v;
        }

        inline uint16_t readU16(const uint8_t *rdram, uint32_t addr) noexcept
        {
            if (!rdram || addr == 0u)
                return 0u;
            const uint8_t *ptr = getConstMemPtr(rdram, addr);
            if (!ptr)
                return 0u;
            uint32_t offset = 0u;
            bool scratch = false;
            if (!ps2ResolveGuestPointer(addr, offset, scratch))
                return 0u;
            const uint32_t limit = scratch ? PS2_SCRATCHPAD_SIZE : PS2_RAM_SIZE;
            if (static_cast<uint64_t>(offset) + 2ull > static_cast<uint64_t>(limit))
                return 0u;
            uint16_t v = 0u;
            std::memcpy(&v, ptr, 2);
            return v;
        }

        inline float readF32(const uint8_t *rdram, uint32_t addr) noexcept
        {
            const uint32_t bits = readU32(rdram, addr);
            float f = 0.0f;
            std::memcpy(&f, &bits, sizeof(f));
            return f;
        }

        inline bool readFileBytes(const std::filesystem::path &p, std::string &out)
        {
            std::ifstream in(p, std::ios::binary | std::ios::ate);
            if (!in.is_open())
                return false;
            const std::streamoff sz = in.tellg();
            if (sz <= 0)
                return false;
            out.resize(static_cast<size_t>(sz));
            in.seekg(0, std::ios::beg);
            in.read(out.data(), sz);
            return static_cast<bool>(in);
        }

        inline std::filesystem::path stringsBaseDir()
        {
            if (const char *envDir = std::getenv("BASARA_TRANSLATIONS_DIR"); envDir && *envDir)
                return std::filesystem::path(envDir) / "strings";
            const std::filesystem::path ini(basara::settings::iniPath());
            return basara::recomp_launcher::resolveBundledSubdir(
                std::filesystem::path("translations") / "strings",
                ini.has_parent_path() ? ini.parent_path() : std::filesystem::path());
        }

        inline std::filesystem::path untranslatedLogPath()
        {
            const std::filesystem::path ini = basara::settings::iniPath();
            if (ini.has_parent_path())
                return ini.parent_path() / "04_LOGS" / "untranslated_strings.log";
            return std::filesystem::path("04_LOGS") / "untranslated_strings.log";
        }

        inline bool skipWs(const std::string &s, size_t &i) noexcept
        {
            while (i < s.size())
            {
                const unsigned char c = static_cast<unsigned char>(s[i]);
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
                    return true;
                ++i;
            }
            return false;
        }

        inline void appendUtf8(std::string &out, uint32_t cp)
        {
            if (cp < 0x80u)
            {
                out.push_back(static_cast<char>(cp));
            }
            else if (cp < 0x800u)
            {
                out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            }
            else if (cp < 0x10000u)
            {
                out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            }
            else
            {
                out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
                out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            }
        }

        inline int hexDigit(char c) noexcept
        {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
            return -1;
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
                    case 'u':
                        if (i + 4 <= s.size())
                        {
                            uint32_t cp = 0u;
                            bool ok = true;
                            for (int k = 0; k < 4; ++k)
                            {
                                const int d = hexDigit(s[i + k]);
                                if (d < 0) { ok = false; break; }
                                cp = (cp << 4) | static_cast<uint32_t>(d);
                            }
                            if (ok)
                            {
                                i += 4;
                                appendUtf8(out, cp);
                            }
                        }
                        break;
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

        inline bool parseJsonInt(const std::string &s, size_t &i, int64_t &out) noexcept
        {
            if (!skipWs(s, i))
                return false;
            const size_t start = i;
            bool neg = false;
            if (s[i] == '-')
            {
                neg = true;
                ++i;
            }
            if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i])))
            {
                i = start;
                return false;
            }
            int64_t val = 0;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i])))
            {
                val = val * 10 + (s[i] - '0');
                ++i;
            }
            out = neg ? -val : val;
            return true;
        }

        inline bool skipJsonValue(const std::string &s, size_t &i)
        {
            if (!skipWs(s, i))
                return false;
            const char c = s[i];
            if (c == '"')
            {
                std::string dummy;
                return parseJsonString(s, i, dummy);
            }
            if (c == '{' || c == '[')
            {
                const char closeCh = (c == '{') ? '}' : ']';
                int depth = 0;
                while (i < s.size())
                {
                    const char cur = s[i];
                    if (cur == '"')
                    {
                        std::string dummy;
                        if (!parseJsonString(s, i, dummy))
                            return false;
                        continue;
                    }
                    if (cur == c) ++depth;
                    else if (cur == closeCh)
                    {
                        --depth;
                        ++i;
                        if (depth == 0)
                            return true;
                        continue;
                    }
                    ++i;
                }
                return false;
            }
            while (i < s.size())
            {
                const char cur = s[i];
                if (cur == ',' || cur == '}' || cur == ']')
                    return true;
                ++i;
            }
            return true;
        }

        inline bool parseFpkRef(const std::string &ref, uint32_t &fidOut, uint32_t &tblOut, uint32_t &recOut) noexcept
        {
            if (ref.size() < 7 || ref[0] != 'f' || ref[1] != 'p' || ref[2] != 'k')
                return false;
            size_t p1 = ref.find(':', 3);
            if (p1 == std::string::npos)
                return false;
            size_t p2 = ref.find(':', p1 + 1);
            if (p2 == std::string::npos)
                return false;
            fidOut = static_cast<uint32_t>(std::strtoul(ref.c_str() + 3, nullptr, 10));
            tblOut = static_cast<uint32_t>(std::strtoul(ref.c_str() + p1 + 1, nullptr, 10));
            recOut = static_cast<uint32_t>(std::strtoul(ref.c_str() + p2 + 1, nullptr, 10));
            return true;
        }

        inline void loadTableHashesLocked(State &st, const std::filesystem::path &path)
        {
            std::string s;
            if (!readFileBytes(path, s))
                return;
            st.hashToFidTbl.reserve(12000u);
            size_t i = 0u;
            if (!skipWs(s, i) || s[i] != '{')
                return;
            ++i;
            while (skipWs(s, i))
            {
                if (s[i] == '}') { ++i; break; }
                if (s[i] == ',') { ++i; continue; }
                std::string key;
                if (!parseJsonString(s, i, key)) break;
                if (!skipWs(s, i) || s[i] != ':') break;
                ++i;
                if (key == "hashes" && skipWs(s, i) && s[i] == '{')
                {
                    ++i;
                    while (skipWs(s, i))
                    {
                        if (s[i] == '}') { ++i; break; }
                        if (s[i] == ',') { ++i; continue; }
                        std::string hexHash;
                        if (!parseJsonString(s, i, hexHash)) break;
                        if (!skipWs(s, i) || s[i] != ':') break;
                        ++i;
                        std::string val;
                        if (!parseJsonString(s, i, val)) break;
                        const size_t colon = val.find(':');
                        if (colon != std::string::npos)
                        {
                            const uint64_t h = std::strtoull(hexHash.c_str(), nullptr, 16);
                            const uint32_t fid = static_cast<uint32_t>(std::strtoul(val.c_str(), nullptr, 10));
                            const uint32_t tbl = static_cast<uint32_t>(std::strtoul(val.c_str() + colon + 1, nullptr, 10));
                            st.hashToFidTbl[h] = (fid << 4) | (tbl & 0xFu);
                        }
                    }
                }
                else
                {
                    if (!skipJsonValue(s, i)) break;
                }
            }
        }

        inline void loadUnitIndexLocked(State &st, const std::filesystem::path &path)
        {
            std::string s;
            if (!readFileBytes(path, s))
                return;
            st.unitIds.reserve(10000u);
            st.unitIdToIdx.reserve(10000u);
            st.refToUnitIdx.reserve(250000u);

            size_t i = 0u;
            if (!skipWs(s, i) || s[i] != '{')
                return;
            ++i;
            while (skipWs(s, i))
            {
                if (s[i] == '}') { ++i; break; }
                if (s[i] == ',') { ++i; continue; }
                std::string topKey;
                if (!parseJsonString(s, i, topKey)) break;
                if (!skipWs(s, i) || s[i] != ':') break;
                ++i;
                if (topKey == "unit_ids" && skipWs(s, i) && s[i] == '[')
                {
                    ++i;
                    while (skipWs(s, i))
                    {
                        if (s[i] == ']') { ++i; break; }
                        if (s[i] == ',') { ++i; continue; }
                        std::string unitId;
                        if (!parseJsonString(s, i, unitId)) break;
                        if (st.unitIdToIdx.find(unitId) == st.unitIdToIdx.end())
                        {
                            const uint32_t idx = static_cast<uint32_t>(st.unitIds.size());
                            st.unitIds.push_back(std::move(unitId));
                            st.unitIdToIdx.emplace(st.unitIds.back(), idx);
                        }
                    }
                }
                else if (topKey == "units" && skipWs(s, i) && s[i] == '{')
                {
                    ++i;
                    while (skipWs(s, i))
                    {
                        if (s[i] == '}') { ++i; break; }
                        if (s[i] == ',') { ++i; continue; }
                        std::string unitId;
                        if (!parseJsonString(s, i, unitId)) break;
                        if (!skipWs(s, i) || s[i] != ':') break;
                        ++i;
                        if (!skipWs(s, i) || s[i] != '{') break;
                        ++i;

                        uint32_t unitIdx = static_cast<uint32_t>(st.unitIds.size());
                        auto itExisting = st.unitIdToIdx.find(unitId);
                        if (itExisting == st.unitIdToIdx.end())
                        {
                            st.unitIds.push_back(unitId);
                            st.unitIdToIdx.emplace(unitId, unitIdx);
                        }
                        else
                        {
                            unitIdx = itExisting->second;
                        }

                        while (skipWs(s, i))
                        {
                            if (s[i] == '}') { ++i; break; }
                            if (s[i] == ',') { ++i; continue; }
                            std::string fkey;
                            if (!parseJsonString(s, i, fkey)) break;
                            if (!skipWs(s, i) || s[i] != ':') break;
                            ++i;
                            if (fkey == "refs" && skipWs(s, i) && s[i] == '[')
                            {
                                ++i;
                                while (skipWs(s, i))
                                {
                                    if (s[i] == ']') { ++i; break; }
                                    if (s[i] == ',') { ++i; continue; }
                                    std::string refStr;
                                    if (!parseJsonString(s, i, refStr)) break;
                                    uint32_t fid = 0u, tbl = 0u, rec = 0u;
                                    if (parseFpkRef(refStr, fid, tbl, rec))
                                    {
                                        st.refToUnitIdx[packRefKey(fid, tbl, rec)] = unitIdx;
                                    }
                                }
                            }
                            else
                            {
                                if (!skipJsonValue(s, i)) break;
                            }
                        }
                    }
                }
                else if ((topKey == "battle_tbl1" || topKey == "battle_tbl0") && skipWs(s, i) && s[i] == '{')
                {
                    const uint32_t targetTbl = (topKey == "battle_tbl1") ? 1u : 0u;
                    ++i;
                    while (skipWs(s, i))
                    {
                        if (s[i] == '}') { ++i; break; }
                        if (s[i] == ',') { ++i; continue; }
                        std::string fidStr;
                        if (!parseJsonString(s, i, fidStr)) break;
                        if (!skipWs(s, i) || s[i] != ':') break;
                        ++i;
                        if (!skipWs(s, i) || s[i] != '[') break;
                        const uint32_t fid = static_cast<uint32_t>(std::strtoul(fidStr.c_str(), nullptr, 10));
                        ++i;
                        bool firstElem = true;
                        while (skipWs(s, i))
                        {
                            if (s[i] == ']') { ++i; break; }
                            if (s[i] == ',') { ++i; continue; }
                            if (firstElem && targetTbl < 2u && s[i] == '"')
                            {
                                firstElem = false;
                                std::string baseStr;
                                if (!parseJsonString(s, i, baseStr)) break;
                                const uint32_t baseFid = static_cast<uint32_t>(std::strtoul(baseStr.c_str(), nullptr, 10));
                                st.battleBaseFid[targetTbl][fid] = baseFid;
                                continue;
                            }
                            firstElem = false;
                            int64_t recVal = 0;
                            if (!parseJsonInt(s, i, recVal)) break;
                            if (!skipWs(s, i) || s[i] != ',') break;
                            ++i;
                            int64_t uidxVal = -1;
                            if (!parseJsonInt(s, i, uidxVal)) break;
                            if (recVal >= 0)
                            {
                                const uint32_t mapped = (uidxVal < 0) ? UINT32_MAX : static_cast<uint32_t>(uidxVal);
                                st.refToUnitIdx[packRefKey(fid, targetTbl, static_cast<uint32_t>(recVal))] = mapped;
                            }
                        }
                    }
                }
                else
                {
                    if (!skipJsonValue(s, i)) break;
                }
            }
        }

        inline void loadLangCatalogFileLocked(State &st, const std::filesystem::path &path)
        {
            std::string s;
            if (!readFileBytes(path, s))
                return;
            size_t i = 0u;
            if (!skipWs(s, i) || s[i] != '{')
                return;
            ++i;
            while (skipWs(s, i))
            {
                if (s[i] == '}') { ++i; break; }
                if (s[i] == ',') { ++i; continue; }
                std::string topKey;
                if (!parseJsonString(s, i, topKey)) break;
                if (!skipWs(s, i) || s[i] != ':') break;
                ++i;
                if (topKey == "strings" && skipWs(s, i) && s[i] == '{')
                {
                    ++i;
                    while (skipWs(s, i))
                    {
                        if (s[i] == '}') { ++i; break; }
                        if (s[i] == ',') { ++i; continue; }
                        std::string ukey;
                        if (!parseJsonString(s, i, ukey)) break;
                        if (!skipWs(s, i) || s[i] != ':') break;
                        ++i;
                        std::string tval;
                        if (!parseJsonString(s, i, tval)) break;
                        auto it = st.unitIdToIdx.find(ukey);
                        if (it != st.unitIdToIdx.end())
                        {
                            st.idxToText[it->second] = std::move(tval);
                        }
                    }
                }
                else
                {
                    if (!skipJsonValue(s, i)) break;
                }
            }
        }

        inline bool isModalOverlayMsg(uint32_t fid, uint32_t tbl, uint32_t recIdx) noexcept
        {
            switch (fid)
            {
            case 9408u:
                return tbl == 0u && (recIdx == 5u || recIdx == 11u);
            case 9409u:
                return (tbl == 0u && (recIdx == 60u || recIdx == 61u)) ||
                       (tbl == 1u && (recIdx == 102u || recIdx == 103u || recIdx == 106u || recIdx == 107u));
            case 9410u:
                return tbl == 0u && (recIdx == 2u || recIdx == 3u);
            case 9411u:
                return tbl == 0u && ((recIdx >= 1u && recIdx <= 42u) || (recIdx >= 301u && recIdx <= 325u));
            case 9412u:
                return tbl == 0u && recIdx == 9u;
            case 9414u:
                return tbl == 0u && recIdx <= 18u;
            case 9416u:
                return tbl == 1u && (recIdx == 69u || recIdx == 70u || recIdx == 73u || recIdx == 74u);
            case 9417u:
                return (tbl == 0u && recIdx == 2050u) ||
                       (tbl == 1u && (recIdx == 106u || recIdx == 107u || recIdx == 110u || recIdx == 111u ||
                                      recIdx == 119u || recIdx == 135u || recIdx == 147u || recIdx == 148u));
            default:
                return (fid >= 4008u && fid <= 9407u && tbl == 0u && recIdx == 2050u);
            }
        }

        inline bool isBattleModalUnitId(const std::string &uid) noexcept
        {
            return uid == "uac498b0b7b7f" || uid == "u2edc67e5d8df" || uid == "u7717987b7e8d" ||
                   uid == "uc92b4cda8bdf" || uid == "uf901585367d6" || uid == "ud85a36d7ee1a" ||
                   uid == "uaaffcc3a2584" || uid == "ufd957fa31a4c" || uid == "u9640625dd2cc" ||
                   uid == "u0d1d52262478" || uid == "uee5b9f6444c0" || uid == "u3f418a211e9a" ||
                   uid == "ufdc1492d215d" || uid == "u3a9dc3f3d0fe" || uid == "ufb08abee8073";
        }

        inline void loadLanguageShardsLocked(State &st, const std::filesystem::path &dir, const char *code)
        {
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec))
                return;
            const std::string c(code ? code : "");
            if (c.empty())
                return;
            const std::filesystem::path primary = dir / (c + ".json");
            if (std::filesystem::is_regular_file(primary, ec))
                loadLangCatalogFileLocked(st, primary);

            const std::string shardPrefix = c + "_";
            std::vector<std::filesystem::path> shards;
            for (const auto &ent : std::filesystem::directory_iterator(dir, ec))
            {
                if (!ent.is_regular_file(ec))
                    continue;
                const std::string fn = ent.path().filename().string();
                if (fn.size() > shardPrefix.size() + 5u &&
                    fn.compare(0u, shardPrefix.size(), shardPrefix) == 0 &&
                    fn.compare(fn.size() - 5u, 5u, ".json") == 0)
                {
                    shards.push_back(ent.path());
                }
            }
            std::sort(shards.begin(), shards.end(), [](const std::filesystem::path &a, const std::filesystem::path &b) {
                return a.filename().string() < b.filename().string();
            });
            for (const auto &sp : shards)
                loadLangCatalogFileLocked(st, sp);
        }

        inline void ensureLoadedLocked(State &st, int lang)
        {
            const std::filesystem::path baseDir = stringsBaseDir();
            if (!st.staticLoaded)
            {
                st.staticLoaded = true;
                loadTableHashesLocked(st, baseDir / "table_hashes.json");
                loadUnitIndexLocked(st, baseDir / "unit_index.json");
            }
            const uint64_t modSeq = basara::settings::modsReloadSeq();
            if (st.loadedLang == lang && st.loadedModsSeq == modSeq)
                return;
            st.loadedLang = lang;
            st.loadedModsSeq = modSeq;
            st.idxToText.assign(st.unitIds.size(), std::string{});
            if (lang == 0)
                return;

            const char *code = (lang == 1) ? "id" : "en";
            loadLanguageShardsLocked(st, baseDir, code);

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
                    if (basara::mods::modMatchesLanguage(m, code))
                    {
                        loadLanguageShardsLocked(st, m.dir / "translations" / "strings", code);
                        loadLanguageShardsLocked(st, m.dir / "translations", code);
                        const std::filesystem::path customP = m.dir / "translations" / "strings" / "custom.json";
                        const std::filesystem::path overrideP = m.dir / "translations" / "strings" / "override.json";
                        if (std::filesystem::is_regular_file(customP, ec))
                            loadLangCatalogFileLocked(st, customP);
                        if (std::filesystem::is_regular_file(overrideP, ec))
                            loadLangCatalogFileLocked(st, overrideP);
                    }
                    else if (isCustomLang)
                    {
                        loadLanguageShardsLocked(st, m.dir / "translations" / "strings", spec.c_str());
                        loadLanguageShardsLocked(st, m.dir / "translations", spec.c_str());
                        const std::filesystem::path customP = m.dir / "translations" / "strings" / "custom.json";
                        const std::filesystem::path overrideP = m.dir / "translations" / "strings" / "override.json";
                        if (std::filesystem::is_regular_file(customP, ec))
                            loadLangCatalogFileLocked(st, customP);
                        if (std::filesystem::is_regular_file(overrideP, ec))
                            loadLangCatalogFileLocked(st, overrideP);
                    }
                }
            }
        }

        inline uint64_t computeMsgBlobSignature(const uint8_t *rdram, uint32_t msgBufPtr, uint32_t &byteSizeOut) noexcept
        {
            byteSizeOut = 0u;
            if (!rdram || msgBufPtr == 0u)
                return 0u;
            const uint32_t magic = readU32(rdram, msgBufPtr);
            if (magic != 0x47534D23u) // "#MSG"
                return 0u;
            const uint32_t count = readU32(rdram, msgBufPtr + 8u);
            const uint32_t tableOff = readU32(rdram, msgBufPtr + 12u);
            const uint32_t dataOff = readU32(rdram, msgBufPtr + 16u);
            if (count == 0u || count > 0x10000u || tableOff < 20u || dataOff < tableOff)
                return 0u;

            uint32_t maxGlyphEnd = 0u;
            for (uint32_t i = 0u; i < count; ++i)
            {
                const uint32_t s = readU32(rdram, msgBufPtr + tableOff + i * 8u);
                const uint32_t l = readU32(rdram, msgBufPtr + tableOff + i * 8u + 4u);
                if (l <= 0x4000u && s + l > maxGlyphEnd)
                    maxGlyphEnd = s + l;
            }
            const uint32_t totalBytes = dataOff + maxGlyphEnd * 2u;
            if (totalBytes == 0u || totalBytes > 0x800000u)
                return 0u;

            const uint8_t *ptr = getConstMemPtr(rdram, msgBufPtr);
            uint32_t offset = 0u;
            bool scratch = false;
            if (!ptr || !ps2ResolveGuestPointer(msgBufPtr, offset, scratch))
                return 0u;
            const uint32_t limit = scratch ? PS2_SCRATCHPAD_SIZE : PS2_RAM_SIZE;
            if (static_cast<uint64_t>(offset) + totalBytes > static_cast<uint64_t>(limit))
                return 0u;

            uint64_t h = 0xcbf29ce484222325ull;
            for (uint32_t i = 0u; i < totalBytes; ++i)
            {
                h ^= static_cast<uint64_t>(ptr[i]);
                h *= 0x100000001b3ull;
            }
            byteSizeOut = totalBytes;
            return h;
        }

        inline uint64_t quickMsgHeaderSig(const uint8_t *rdram, uint32_t msgBufPtr) noexcept
        {
            const uint32_t w0 = readU32(rdram, msgBufPtr + 0u);
            const uint32_t w2 = readU32(rdram, msgBufPtr + 8u);
            const uint32_t w4 = readU32(rdram, msgBufPtr + 16u);
            return (static_cast<uint64_t>(w0) << 32) ^ (static_cast<uint64_t>(w2) << 16) ^ static_cast<uint64_t>(w4);
        }

        inline bool resolveTableLocked(State &st,
                                       const uint8_t *rdram,
                                       uint32_t mgrAddr,
                                       uint32_t msgDatAddr,
                                       uint32_t &fidOut,
                                       uint32_t &tblOut)
        {
            const uint32_t msgBufPtr = readU32(rdram, msgDatAddr);
            const uint64_t hdrSig = (msgBufPtr != 0u) ? quickMsgHeaderSig(rdram, msgBufPtr) : 0u;
            if (msgBufPtr != 0u)
            {
                auto it = st.bufToFidTbl.find(msgBufPtr);
                if (it != st.bufToFidTbl.end() && it->second.valid && it->second.hdrSig == hdrSig)
                {
                    fidOut = it->second.fid;
                    tblOut = it->second.tbl;
                    return true;
                }
            }

            if (msgBufPtr != 0u)
            {
                uint32_t msgBytes = 0u;
                const uint64_t blobHash = computeMsgBlobSignature(rdram, msgBufPtr, msgBytes);
                if (blobHash != 0u)
                {
                    auto hit = st.hashToFidTbl.find(blobHash);
                    if (hit != st.hashToFidTbl.end())
                    {
                        fidOut = hit->second >> 4;
                        tblOut = hit->second & 0xFu;
                        st.bufToFidTbl[msgBufPtr] = MsgTableRef{fidOut, tblOut, hdrSig, true};
                        return true;
                    }
                }
            }

            auto mit = st.mgrToFid.find(mgrAddr);
            if (mit != st.mgrToFid.end())
            {
                fidOut = mit->second;
                tblOut = (msgDatAddr == mgrAddr + 0xBCu) ? 1u : 0u;
                if (msgBufPtr != 0u)
                    st.bufToFidTbl[msgBufPtr] = MsgTableRef{fidOut, tblOut, hdrSig, true};
                return true;
            }
            return false;
        }

        inline const std::string *lookupTextLocked(const State &st,
                                                   uint32_t fid,
                                                   uint32_t tbl,
                                                   uint32_t recIdx,
                                                   std::string *unitIdOut = nullptr)
        {
            auto lookupExact = [&](uint32_t qFid) -> std::pair<bool, const std::string *> {
                auto it = st.refToUnitIdx.find(packRefKey(qFid, tbl, recIdx));
                if (it == st.refToUnitIdx.end())
                    return {false, nullptr};
                const uint32_t uidx = it->second;
                if (uidx == UINT32_MAX)
                    return {true, nullptr};
                if (unitIdOut && uidx < st.unitIds.size())
                    *unitIdOut = st.unitIds[uidx];
                if (uidx >= st.idxToText.size())
                    return {true, nullptr};
                const std::string &txt = st.idxToText[uidx];
                if (txt.empty())
                    return {true, nullptr};
                return {true, &txt};
            };

            const auto exact = lookupExact(fid);
            if (exact.first)
                return exact.second;
            if (tbl < 2u)
            {
                uint32_t curFid = fid;
                for (int hop = 0; hop < 4; ++hop)
                {
                    auto bit = st.battleBaseFid[tbl].find(curFid);
                    if (bit == st.battleBaseFid[tbl].end())
                        break;
                    curFid = bit->second;
                    const auto baseHit = lookupExact(curFid);
                    if (baseHit.first)
                        return baseHit.second;
                }
            }
            return nullptr;
        }

        inline std::string formatArg(const State &st,
                                     const uint8_t *rdram,
                                     uint32_t fid0,
                                     uint32_t fid1,
                                     uint32_t argsAddr,
                                     uint32_t argIndex,
                                     int depth);

        inline std::string expandTemplate(const State &st,
                                          const uint8_t *rdram,
                                          uint32_t fid0,
                                          uint32_t fid1,
                                          const std::string &tmpl,
                                          uint32_t argsAddr,
                                          int depth,
                                          bool *sawVarHit = nullptr)
        {
            if (depth > 6)
                return tmpl;
            std::string out;
            out.reserve(tmpl.size() + 16u);
            for (size_t i = 0u; i < tmpl.size(); ++i)
            {
                if (tmpl[i] == '{')
                {
                    const size_t close = tmpl.find('}', i + 1u);
                    if (close != std::string::npos && (close - i) <= 16u)
                    {
                        const std::string tag = tmpl.substr(i + 1u, close - i - 1u);
                        if (tag.rfind("VAR:", 0u) == 0u && tag.size() == 8u)
                        {
                            const uint32_t rawCode = static_cast<uint32_t>(std::strtoul(tag.c_str() + 4, nullptr, 16));
                            const int32_t subRec = -static_cast<int32_t>(static_cast<int16_t>(rawCode & 0xFFFFu)) - 10000;
                            if (subRec >= 0)
                            {
                                if (const std::string *subTxt = lookupTextLocked(st, fid1, 1u, static_cast<uint32_t>(subRec)))
                                {
                                    if (sawVarHit)
                                        *sawVarHit = true;
                                    out += expandTemplate(st, rdram, fid0, fid1, *subTxt, argsAddr, depth + 1, sawVarHit);
                                }
                            }
                            i = close;
                            continue;
                        }
                        if (tag.size() == 1u && tag[0] >= '0' && tag[0] <= '3')
                        {
                            const uint32_t argIdx = static_cast<uint32_t>(tag[0] - '0');
                            out += formatArg(st, rdram, fid0, fid1, argsAddr, argIdx, depth + 1);
                            i = close;
                            continue;
                        }
                    }
                }
                out.push_back(tmpl[i]);
            }
            // Collapse doubled spaces created when control-only placeholders expand to "".
            std::string cleaned;
            cleaned.reserve(out.size());
            bool prevSpace = false;
            for (char c : out)
            {
                if (c == ' ')
                {
                    if (!prevSpace && !cleaned.empty() && cleaned.back() != '\n')
                        cleaned.push_back(c);
                    prevSpace = true;
                }
                else
                {
                    prevSpace = false;
                    cleaned.push_back(c);
                }
            }
            while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '\n'))
                cleaned.pop_back();
            return cleaned;
        }

        inline std::string formatArg(const State &st,
                                     const uint8_t *rdram,
                                     uint32_t fid0,
                                     uint32_t fid1,
                                     uint32_t argsAddr,
                                     uint32_t argIndex,
                                     int depth)
        {
            if (argsAddr == 0u)
                return std::string{"?"};
            const uint32_t slotAddr = argsAddr + argIndex * 8u;
            const uint32_t argType = readU32(rdram, slotAddr + 0u);
            const uint32_t argVal = readU32(rdram, slotAddr + 4u);
            if (argType == 0u)
            {
                const uint32_t recIdx = argVal & 0xFFFFu;
                if (const std::string *subTxt = lookupTextLocked(st, fid0, 0u, recIdx))
                    return expandTemplate(st, rdram, fid0, fid1, *subTxt, 0u, depth + 1);
                return std::string{};
            }
            if (argType == 2u)
            {
                float fv = 0.0f;
                std::memcpy(&fv, &argVal, sizeof(fv));
                if (!std::isfinite(fv))
                    return std::string{"0"};
                char buf[32];
                if (std::fabs(fv - std::round(fv)) < 0.005f)
                    std::snprintf(buf, sizeof(buf), "%.0f", fv);
                else
                    std::snprintf(buf, sizeof(buf), "%.1f", fv);
                return std::string(buf);
            }
            return std::to_string(static_cast<int32_t>(argVal));
        }

        inline bool trySynthesizePureVarTemplateLocked(const uint8_t *rdram,
                                                       uint32_t msgDatAddr,
                                                       uint32_t recIdx,
                                                       std::string &tmplOut,
                                                       int32_t &singleSubRecOut) noexcept
        {
            tmplOut.clear();
            singleSubRecOut = -1;
            const uint32_t msgBufPtr = readU32(rdram, msgDatAddr);
            if (!rdram || msgBufPtr == 0u)
                return false;
            if (readU32(rdram, msgBufPtr) != 0x47534D23u) // "#MSG"
                return false;
            const uint32_t count = readU32(rdram, msgBufPtr + 8u);
            const uint32_t tableOff = readU32(rdram, msgBufPtr + 12u);
            const uint32_t dataOff = readU32(rdram, msgBufPtr + 16u);
            if (recIdx >= count || tableOff < 20u || dataOff < tableOff)
                return false;
            const uint32_t start = readU32(rdram, msgBufPtr + tableOff + recIdx * 8u);
            const uint32_t len = readU32(rdram, msgBufPtr + tableOff + recIdx * 8u + 4u);
            if (len == 0u || len > 256u)
                return false;
            const uint32_t dataBase = msgBufPtr + dataOff + start * 2u;
            uint32_t varCount = 0u;
            uint32_t k = 0u;
            while (k < len)
            {
                const uint16_t g = readU16(rdram, dataBase + k * 2u);
                if (g == 0xFFFFu)
                {
                    bool moreVar = false;
                    for (uint32_t m = k + 1u; m < len; ++m)
                    {
                        const uint16_t ng = readU16(rdram, dataBase + m * 2u);
                        if (ng < 0xC000u || ng == 0xFC11u)
                            return false;
                        if (ng >= 0xD000u && ng < 0xF000u)
                        {
                            moreVar = true;
                            break;
                        }
                    }
                    if (!moreVar)
                        break;
                    if (!tmplOut.empty() && tmplOut.back() != '|')
                        tmplOut.push_back('|');
                    ++k;
                    continue;
                }
                if (g == 0xFFFEu) { tmplOut.push_back('\n'); ++k; continue; }
                if (g == 0xFFFDu || g == 0xFF91u || g == 0xFC12u) { ++k; continue; }
                if (g == 0xFF92u || g == 0xFC16u || g == 0xFC10u || g == 0xFFFBu || g == 0xFFFAu) { k += 2u; continue; }
                if (g == 0xFED2u) { k += 3u; continue; }
                if (g == 0xFC17u)
                {
                    if (!tmplOut.empty() && tmplOut.back() != '|')
                        tmplOut.push_back('|');
                    k += 4u;
                    continue;
                }
                if (g >= 0xD000u && g < 0xF000u)
                {
                    if (!tmplOut.empty() && tmplOut.back() == '}')
                        tmplOut.push_back(' ');
                    char buf[16];
                    std::snprintf(buf, sizeof(buf), "{VAR:%04X}", static_cast<unsigned>(g));
                    tmplOut += buf;
                    ++varCount;
                    if (varCount == 1u)
                        singleSubRecOut = -static_cast<int32_t>(static_cast<int16_t>(g)) - 10000;
                    else
                        singleSubRecOut = -1;
                    ++k;
                    continue;
                }
                if (g == 0xFC11u || g < 0xC000u)
                    return false;
                ++k;
            }
            return varCount > 0u;
        }

        inline void maybeLogUntranslatedLocked(State &st,
                                               uint32_t fid,
                                               uint32_t tbl,
                                               uint32_t recIdx,
                                               const std::string &unitId,
                                               float x,
                                               float y,
                                               uint32_t flags)
        {
            if (!basara::settings::logUntranslatedStrings() || st.loggedCount >= 500u)
                return;
            const uint64_t key = packRefKey(fid, tbl, recIdx);
            if (!st.loggedUntranslated.insert(key).second)
                return;
            ++st.loggedCount;

            std::error_code ec;
            const std::filesystem::path logP = untranslatedLogPath();
            std::filesystem::create_directories(logP.parent_path(), ec);
            std::ofstream out(logP, std::ios::app);
            if (out.is_open())
            {
                out << "fid=" << fid << " tbl=" << tbl << " rec=" << recIdx
                    << " unit=" << (unitId.empty() ? "none" : unitId)
                    << " x=" << x << " y=" << y << " flags=0x" << std::hex << flags << std::dec << "\n";
            }
        }
    } // namespace detail

    inline void preloadAsync()
    {
        const int lang = basara::settings::textLanguage();
        if (lang == 0)
            return;
        // Ensure State singleton is constructed before PreloadGuard so ~PreloadGuard joins before ~State runs.
        (void)detail::state();
        struct PreloadGuard
        {
            std::thread worker;
            ~PreloadGuard()
            {
                if (worker.joinable())
                    worker.join();
            }
        };
        static PreloadGuard s_guard;
        static std::once_flag s_once;
        std::call_once(s_once, [lang]() {
            s_guard.worker = std::thread([lang]() {
                detail::State tmp;
                detail::ensureLoadedLocked(tmp, lang);
                auto &st = detail::state();
                std::lock_guard<std::mutex> lock(st.mutex);
                if (!st.staticLoaded)
                {
                    st.staticLoaded = tmp.staticLoaded;
                    st.loadedLang = tmp.loadedLang;
                    st.loadedModsSeq = tmp.loadedModsSeq;
                    st.unitIds = std::move(tmp.unitIds);
                    st.idxToText = std::move(tmp.idxToText);
                    st.unitIdToIdx = std::move(tmp.unitIdToIdx);
                    st.refToUnitIdx = std::move(tmp.refToUnitIdx);
                    st.hashToFidTbl = std::move(tmp.hashToFidTbl);
                    st.battleBaseFid[0] = std::move(tmp.battleBaseFid[0]);
                    st.battleBaseFid[1] = std::move(tmp.battleBaseFid[1]);
                }
            });
        });
    }

    inline void noteLoadMsgPack(const uint8_t *rdram, uint32_t mgrAddr, uint32_t fid)
    {
        auto &st = detail::state();
        std::lock_guard<std::mutex> lock(st.mutex);
        st.mgrToFid[mgrAddr] = fid;

        const uint32_t dat0 = detail::readU32(rdram, mgrAddr + 0xA8u);
        const uint32_t dat1 = detail::readU32(rdram, mgrAddr + 0xBCu);
        if (dat0 != 0u)
            st.bufToFidTbl[dat0] = detail::MsgTableRef{fid, 0u, detail::quickMsgHeaderSig(rdram, dat0), true};
        if (dat1 != 0u)
            st.bufToFidTbl[dat1] = detail::MsgTableRef{fid, 1u, detail::quickMsgHeaderSig(rdram, dat1), true};
    }

    struct PreparedDraw
    {
        bool suppressOriginal = false;
        uint32_t bridgeSeq = 0u;
        basara::text_bridge::DrawTextCmd cmd;
    };

    inline bool prepareLocalizedDraw(const uint8_t *rdram, const R5900Context *ctx, PreparedDraw &out)
    {
        out = {};
        const int lang = basara::settings::textLanguage();
        if (lang == 0 || !rdram || !ctx)
            return false;

        const uint32_t mgrAddr = GPR_U32(ctx, 5);    // $a1
        const uint32_t recIdx = GPR_U32(ctx, 6) & 0xFFFFu; // $a2
        const uint32_t subIdx = GPR_U32(ctx, 7);     // $a3
        const uint32_t argsAddr = GPR_U32(ctx, 8);   // $t0
        const uint32_t rgbaPtr = GPR_U32(ctx, 9);    // $t1
        const uint32_t msgDatAddr = GPR_U32(ctx, 10); // $t2
        const uint32_t glyphPivot = GPR_U32(ctx, 11); // $t3 (0x1EC sprite pivot: bits 0xF0 = 0x10 midY, 0x20 bottomY)
        const uint32_t spAddr = GPR_U32(ctx, 29);     // $sp (0x1CB288 reads block align flags from sp+0 and skipAlign from sp+8)
        const uint32_t skipAlign = detail::readU32(rdram, spAddr + 8u);
        const uint32_t flags = (skipAlign == 0u) ? detail::readU32(rdram, spAddr + 0u) : 0u;

        const float ps2X = ctx->f[12];
        const float ps2Y = ctx->f[13];
        float scaleX = ctx->f[14];
        float scaleY = ctx->f[15];
        const float boxWArg = ctx->f[16];     // -1.0f if unset; positive = PS2 wrap/box width
        float scaleYExtra = ctx->f[17];       // 1.0f default vertical stretch factor
        if (!std::isfinite(ps2X) || !std::isfinite(ps2Y))
            return false;
        if (!std::isfinite(scaleY) || scaleY <= 0.05f || scaleY > 4.0f)
            scaleY = 1.0f;
        if (!std::isfinite(scaleX) || scaleX <= 0.05f || scaleX > 4.0f)
            scaleX = scaleY;
        if (!std::isfinite(scaleYExtra) || scaleYExtra < 0.35f || scaleYExtra > 2.5f)
            scaleYExtra = 1.0f;

        auto &st = detail::state();
        std::string finalText;
        bool isModal = false;
        uint32_t resolvedFid = 0xFFFFFFFFu;
        uint32_t resolvedTbl = 0u;
        std::string unitId;
        {
            std::lock_guard<std::mutex> lock(st.mutex);
            detail::ensureLoadedLocked(st, lang);

            uint32_t fid = 0xFFFFFFFFu;
            uint32_t tbl = 0u;
            if (!detail::resolveTableLocked(st, rdram, mgrAddr, msgDatAddr, fid, tbl))
                return false;
            resolvedFid = fid;
            resolvedTbl = tbl;

            uint32_t fid0 = fid;
            uint32_t fid1 = fid;
            if (mgrAddr != 0u)
            {
                uint32_t tmpTbl = 0u;
                detail::resolveTableLocked(st, rdram, mgrAddr, mgrAddr + 0xA8u, fid0, tmpTbl);
                detail::resolveTableLocked(st, rdram, mgrAddr, mgrAddr + 0xBCu, fid1, tmpTbl);
            }

            const std::string *tmpl = detail::lookupTextLocked(st, fid, tbl, recIdx, &unitId);
            std::string synthTmpl;
            int32_t singleSubRec = -1;
            bool synthesized = false;
            if (!tmpl && tbl == 0u)
            {
                if (detail::trySynthesizePureVarTemplateLocked(rdram, msgDatAddr, recIdx, synthTmpl, singleSubRec))
                {
                    tmpl = &synthTmpl;
                    synthesized = true;
                }
            }
            if (!tmpl)
            {
                detail::maybeLogUntranslatedLocked(st, fid, tbl, recIdx, unitId, ps2X, ps2Y, flags);
                return false;
            }
            bool sawVarHit = false;
            finalText = detail::expandTemplate(st, rdram, fid0, fid1, *tmpl, argsAddr, 0, &sawVarHit);
            if (synthesized && (!sawVarHit || finalText.empty()))
            {
                detail::maybeLogUntranslatedLocked(st, fid, tbl, recIdx, unitId, ps2X, ps2Y, flags);
                return false;
            }
            std::string subUid;
            if (singleSubRec >= 0)
                detail::lookupTextLocked(st, fid1, 1u, static_cast<uint32_t>(singleSubRec), &subUid);
            else if (tmpl->size() == 10u && tmpl->rfind("{VAR:", 0u) == 0u && tmpl->back() == '}')
            {
                const uint32_t rc = static_cast<uint32_t>(std::strtoul(tmpl->c_str() + 5, nullptr, 16));
                const int32_t sr = -static_cast<int32_t>(static_cast<int16_t>(rc & 0xFFFFu)) - 10000;
                if (sr >= 0)
                    detail::lookupTextLocked(st, fid1, 1u, static_cast<uint32_t>(sr), &subUid);
            }
            isModal = detail::isModalOverlayMsg(fid, tbl, recIdx) ||
                      detail::isBattleModalUnitId(unitId) ||
                      (!subUid.empty() && detail::isBattleModalUnitId(subUid));
        }

        if (finalText.find('|') != std::string::npos)
        {
            size_t partIdx = 0u;
            size_t start = 0u;
            bool foundPart = false;
            while (start <= finalText.size())
            {
                const size_t sep = finalText.find('|', start);
                const size_t end = (sep == std::string::npos) ? finalText.size() : sep;
                if (partIdx == subIdx)
                {
                    finalText = finalText.substr(start, end - start);
                    foundPart = true;
                    break;
                }
                if (sep == std::string::npos)
                    break;
                ++partIdx;
                start = sep + 1u;
            }
            if (!foundPart)
            {
                out.suppressOriginal = true;
                return false;
            }
            while (!finalText.empty() && (finalText.front() == ' ' || finalText.front() == '\n'))
                finalText.erase(finalText.begin());
            while (!finalText.empty() && (finalText.back() == ' ' || finalText.back() == '\n'))
                finalText.pop_back();
        }

        if (finalText.empty())
        {
            out.suppressOriginal = true;
            return false; // Control-only record translated to "": suppress original placeholders too.
        }

        // Read PS2 RGBA (0.0f..128.0f nominal scale) from rgbaPtr or cMsgManager color stack.
        float fr = 128.0f, fg = 128.0f, fb = 128.0f, fa = 128.0f;
        const uint32_t colorSrc = (rgbaPtr != 0u) ? rgbaPtr : (mgrAddr + 0x110u);
        if (colorSrc != 0u)
        {
            const float rr = detail::readF32(rdram, colorSrc + 0u);
            const float rg = detail::readF32(rdram, colorSrc + 4u);
            const float rb = detail::readF32(rdram, colorSrc + 8u);
            const float ra = detail::readF32(rdram, colorSrc + 12u);
            if (std::isfinite(rr) && std::isfinite(rg) && std::isfinite(rb) && std::isfinite(ra) &&
                rr >= 0.0f && rg >= 0.0f && rb >= 0.0f && ra >= 0.0f &&
                rr <= 256.0f && rg <= 256.0f && rb <= 256.0f && ra <= 256.0f)
            {
                fr = rr; fg = rg; fb = rb; fa = ra;
            }
        }
        auto toByte = [](float c) -> uint8_t {
            return static_cast<uint8_t>(std::clamp(c * (255.0f / 128.0f), 0.0f, 255.0f));
        };
        const uint8_t alphaByte = toByte(fa);
        if (alphaByte == 0u)
        {
            out.suppressOriginal = true;
            return false; // Suppress JP too since record is translated, and invisible at alpha 0.
        }

        uint16_t fh = 20u;
        const uint32_t fcdHdr = detail::readU32(rdram, mgrAddr + 0x9Cu);
        if (fcdHdr != 0u)
        {
            const uint16_t rawFh = detail::readU16(rdram, fcdHdr + 6u);
            if (rawFh >= 8u && rawFh <= 64u)
                fh = rawFh;
        }
        const float effScaleY = std::clamp(scaleY * scaleYExtra, 0.25f, 4.0f);
        const float fontH = std::clamp(static_cast<float>(fh) * effScaleY, 10.0f, 44.0f);
        const float xyRatio = scaleX / std::max(effScaleY, 0.25f);

        basara::text_bridge::DrawTextCmd cmd;
        cmd.ps2X = ps2X;
        cmd.ps2Y = ps2Y;
        cmd.fontPs2H = fontH;
        cmd.horizScale = std::clamp(0.92f + (xyRatio - 1.0f) * 0.55f, 0.72f, 1.12f);
        cmd.centered = (flags & 0x01u) != 0u;
        cmd.rightAligned = (flags & 0x02u) != 0u;
        cmd.isHeader = (fontH >= 21.5f) || (cmd.centered && fontH >= 19.5f);

        // Estimate max horizontal bounds: respect explicit f[16] boxW first, then screen edges & contextual widget cards.
        float maxW = 0.0f;
        if (std::isfinite(boxWArg) && boxWArg > 16.0f && boxWArg < 490.0f)
        {
            maxW = boxWArg;
        }
        else if (cmd.centered)
        {
            const float half = std::min(ps2X - 20.0f, 492.0f - ps2X);
            if (half > 30.0f)
                maxW = half * 2.0f;
        }
        else if (cmd.rightAligned)
        {
            if (ps2X > 54.0f)
                maxW = ps2X - 24.0f;
        }
        else if (ps2X >= 0.0f && ps2X < 450.0f)
        {
            maxW = 492.0f - ps2X;
        }

        const bool noNewline = (finalText.find('\n') == std::string::npos);
        // Free Battle stage titles (both tbl=0 {VAR:...} wrappers 100..178 and tbl=1 direct 111..178) shift
        // diagonally across X~36..310 and share a fixed ~175px ribbon before difficulty stars.
        if (noNewline && !cmd.centered && !cmd.rightAligned &&
            resolvedFid == 9409u &&
            ((resolvedTbl == 0u && recIdx >= 100u && recIdx <= 178u) ||
             (resolvedTbl == 1u && recIdx >= 111u && recIdx <= 178u)) &&
            ps2X >= 36.0f && ps2X <= 310.0f)
        {
            const float stageMaxW = std::min(175.0f, 486.0f - ps2X);
            if (stageMaxW > 60.0f)
            {
                maxW = (maxW > 0.0f) ? std::min(maxW, stageMaxW) : stageMaxW;
                cmd.singleLineFit = true;
            }
        }
        // In-battle dialogue banner spans X~80..386 (right portrait) or ~426 (left portrait) at Y~290..330.
        else if (!isModal && !cmd.centered && !cmd.rightAligned &&
                 resolvedFid < 9408u &&
                 ps2X >= 75.0f && ps2X <= 200.0f &&
                 ps2Y >= 285.0f && ps2Y <= 385.0f &&
                 fontH >= 15.0f && fontH <= 26.0f)
        {
            const float rightEdge = (ps2X < 120.0f) ? 386.0f : 426.0f;
            const float dlgCapW = std::max(60.0f, rightEdge - ps2X);
            maxW = std::min(dlgCapW, std::max(maxW, 305.0f));
            if (ps2Y <= 345.0f)
            {
                cmd.maxBoxPs2H = 31.0f;
                cmd.centerBoxV = true;
            }
        }
        // Weapon / skill label above player HP bar: keep compact <= 16.5f height inside 148px on one line.
        else if (!isModal && !cmd.centered && !cmd.rightAligned &&
                 (resolvedFid == 9408u || resolvedFid == 9410u || (resolvedFid >= 4008u && resolvedFid <= 9407u)) &&
                 ps2X >= 120.0f && ps2X <= 220.0f &&
                 ps2Y >= 325.0f && ps2Y <= 398.0f)
        {
            cmd.fontPs2H = std::min(cmd.fontPs2H, 16.5f);
            maxW = 148.0f;
            cmd.singleLineFit = true;
        }
        // Camp & Pause Victory/Defeat condition boxes:
        // - Camp (ps2Y 120..265, ps2X 40..145): right edge X~268 (before stage preview frame).
        // - Pause Menu Victory Goal (ps2Y 40..120, ps2X 85..145) & Defeat Cond (ps2Y 120..180): right edge X~260 (before minimap divider at X=272).
        else if (!isModal && !cmd.centered && !cmd.rightAligned &&
                 (resolvedFid == 9408u || resolvedFid == 9410u || resolvedFid == 9412u || resolvedFid == 9416u || resolvedFid == 9417u ||
                  (resolvedFid >= 4008u && resolvedFid <= 9407u)) &&
                 ((ps2X >= 40.0f && ps2X <= 145.0f && ps2Y >= 120.0f && ps2Y <= 265.0f) ||
                  (ps2X >= 85.0f && ps2X <= 145.0f && ps2Y >= 40.0f && ps2Y < 120.0f)))
        {
            const bool isPauseBox = (ps2Y < 120.0f) || resolvedFid == 9417u || resolvedFid == 9416u ||
                                    (resolvedFid >= 4008u && resolvedFid <= 9407u);
            const float boxMaxW = (isPauseBox ? 260.0f : 268.0f) - ps2X;
            if (boxMaxW > 65.0f)
                maxW = (maxW > 0.0f) ? std::min(maxW, boxMaxW) : boxMaxW;
            if (noNewline && finalText.size() <= 30u)
            {
                cmd.singleLineFit = true;
            }
            else
            {
                cmd.maxBoxPs2H = isPauseBox ? 48.0f : 44.0f;
                cmd.centerBoxV = true;
            }
        }
        // Pause Menu top-left stage title (battle FPK tbl=0 rec=1902, x~40, y~30): keep single-line left of timer (X~396).
        else if (noNewline && !isModal && !cmd.centered && !cmd.rightAligned &&
                 (resolvedFid >= 4008u && resolvedFid <= 9407u) && resolvedTbl == 0u && recIdx == 1902u &&
                 ps2X >= 20.0f && ps2X <= 80.0f && ps2Y >= 8.0f && ps2Y <= 48.0f)
        {
            const float titleMaxW = 372.0f - ps2X;
            if (titleMaxW > 120.0f)
            {
                maxW = (maxW > 0.0f) ? std::min(maxW, titleMaxW) : titleMaxW;
                cmd.singleLineFit = true;
            }
        }
        // Pause Menu right-hand action list (battle FPK tbl=0 rec>=1900 or fpk9417/9416/9409; settled x~319, slide-in x~558).
        else if (noNewline && !isModal && !cmd.centered && !cmd.rightAligned &&
                 (((resolvedFid >= 4008u && resolvedFid <= 9407u) && resolvedTbl == 0u && recIdx >= 1900u) ||
                  resolvedFid == 9417u || resolvedFid == 9416u || resolvedFid == 9409u) &&
                 ps2X >= 285.0f && ps2X <= 580.0f &&
                 ps2Y >= 200.0f && ps2Y <= 385.0f &&
                 finalText.size() <= 40u)
        {
            const float pauseBtnMaxW = (ps2X <= 360.0f) ? (470.0f - ps2X) : 151.0f;
            if (pauseBtnMaxW > 80.0f)
            {
                maxW = (maxW > 0.0f) ? std::min(maxW, pauseBtnMaxW) : pauseBtnMaxW;
                cmd.singleLineFit = true;
            }
        }
        // Pause Menu left-column "Spoils" label (battle FPK tbl=0 rec=1964 or 9417:1:63 / 9416:1:14): keep left of gift icon (X~115).
        else if (noNewline && !isModal && !cmd.centered && !cmd.rightAligned &&
                 (((resolvedFid >= 4008u && resolvedFid <= 9407u) && resolvedTbl == 0u && recIdx == 1964u) ||
                  (resolvedFid == 9417u && recIdx == 63u) || (resolvedFid == 9416u && recIdx == 14u)) &&
                 ps2X >= -260.0f && ps2X <= 80.0f &&
                 ps2Y >= 290.0f && ps2Y <= 345.0f)
        {
            const float spoilsMaxW = (ps2X >= 30.0f) ? (110.0f - ps2X) : 70.0f;
            if (spoilsMaxW > 40.0f)
            {
                maxW = (maxW > 0.0f) ? std::min(maxW, spoilsMaxW) : spoilsMaxW;
                cmd.singleLineFit = true;
            }
        }
        // Pause Menu left-column stat labels (K.O. Count, Max Combo, Ryo, EXP): keep left of dynamic stat digits (X~175).
        else if (noNewline && !isModal && !cmd.centered && !cmd.rightAligned &&
                 (((resolvedFid >= 4008u && resolvedFid <= 9407u) && resolvedTbl == 0u && recIdx >= 1960u && recIdx <= 1963u) ||
                  (resolvedFid == 9417u && recIdx >= 59u && recIdx <= 62u) ||
                  (resolvedFid == 9416u && recIdx >= 10u && recIdx <= 13u)) &&
                 ps2X >= -260.0f && ps2X <= 80.0f &&
                 ps2Y >= 155.0f && ps2Y <= 310.0f)
        {
            const float statLblMaxW = (ps2X >= 30.0f) ? (162.0f - ps2X) : 122.0f;
            if (statLblMaxW > 50.0f)
            {
                maxW = (maxW > 0.0f) ? std::min(maxW, statLblMaxW) : statLblMaxW;
                cmd.singleLineFit = true;
            }
        }
        // Bottom control hint bar (e.g. Pause Confirm/Konfirmasi rec=1955 before START icon ~325, Resume Battle rec=1956).
        else if (noNewline && !isModal && !cmd.centered && !cmd.rightAligned &&
                 ps2Y >= 405.0f && ps2Y <= 444.0f &&
                 finalText.size() <= 36u)
        {
            float hintRightEdge = 496.0f;
            if ((resolvedFid >= 4008u && resolvedFid <= 9407u) && resolvedTbl == 0u && recIdx == 1955u &&
                ps2X >= 220.0f && ps2X < 320.0f)
            {
                hintRightEdge = 320.0f;
            }
            const float hintMaxW = hintRightEdge - ps2X;
            if (hintMaxW > 48.0f)
            {
                maxW = (maxW > 0.0f) ? std::min(maxW, hintMaxW) : hintMaxW;
                cmd.singleLineFit = true;
            }
        }
        // Bottom [Battle Info] / Camp & Shop description box: keep inside X<=486 and height<=56px.
        else if (!isModal && !cmd.centered && !cmd.rightAligned &&
                 (resolvedFid == 9408u || resolvedFid == 9410u || resolvedFid == 9412u || resolvedFid == 9417u || resolvedFid == 4117u ||
                  (resolvedFid >= 4008u && resolvedFid <= 9407u)) &&
                 ps2X >= 20.0f && ps2X < 360.0f &&
                 ps2Y >= 330.0f && ps2Y <= 405.0f)
        {
            const float infoMaxW = 486.0f - ps2X;
            if (infoMaxW > 80.0f)
                maxW = (maxW > 0.0f) ? std::min(maxW, infoMaxW) : infoMaxW;
            cmd.maxBoxPs2H = 56.0f;
        }
        // Single-line shop item names, pause stat labels, centered/right-aligned labels: condense/shrink neatly before wrapping.
        else if (noNewline && (cmd.centered || cmd.rightAligned) && finalText.size() <= 40u)
        {
            cmd.singleLineFit = true;
        }
        else if (noNewline && !isModal && !cmd.centered && !cmd.rightAligned &&
                 (resolvedFid == 9409u || resolvedFid == 9410u || resolvedFid == 9415u) && resolvedTbl == 1u && recIdx > 0u &&
                 ps2X >= 75.0f && ps2X <= 235.0f && ps2Y >= 20.0f && ps2Y <= 405.0f &&
                 finalText.size() >= 14u && finalText.size() <= 48u && fontH <= 28.0f)
        {
            constexpr float rowMaxW = 220.0f;
            maxW = (maxW > 0.0f) ? std::min(maxW, rowMaxW) : rowMaxW;
            cmd.singleLineFit = true;
        }
        else if (noNewline && !isModal && !cmd.centered && !cmd.rightAligned &&
                 (resolvedFid == 9408u || resolvedFid == 9417u) && resolvedTbl == 1u && recIdx > 0u &&
                 ps2X >= 32.0f && ps2X < 155.0f && ps2Y >= 70.0f && ps2Y < 325.0f &&
                 finalText.size() <= 36u && fontH <= 21.0f)
        {
            const float colMaxW = 258.0f - ps2X;
            if (colMaxW > 65.0f)
            {
                maxW = (maxW > 0.0f) ? std::min(maxW, colMaxW) : colMaxW;
                cmd.singleLineFit = true;
            }
        }

        cmd.maxPs2W = maxW;

        // 0x1CB288 calls 0x1CACD0 which measures height = (lines - 1) * lineStep (0 for 1 line),
        // applies block flags (0x10 = midY, 0x20 = bottomY) from sp+0, and passes $t3 as per-glyph
        // sprite pivot (0x1EC: 0x10 = midY -> -0.5*fontH, 0x20 = bottomY -> -fontH).
        const uint32_t glyphPivotY = glyphPivot & 0xF0u;
        if (cmd.centerBoxV && cmd.maxBoxPs2H > 8.0f && ((flags & 0x10u) != 0u || glyphPivotY == 0x10u))
        {
            cmd.ps2Y -= cmd.maxBoxPs2H * 0.5f;
        }
        else
        {
            if ((flags & 0x30u) != 0u)
            {
                int lines = 1;
                for (char ch : finalText)
                {
                    if (ch == '\n')
                        ++lines;
                }
                const float extraLinesH = static_cast<float>(lines - 1) * (fontH * 1.15f);
                if ((flags & 0x10u) != 0u)
                    cmd.ps2Y -= extraLinesH * 0.5f;
                else if ((flags & 0x20u) != 0u)
                    cmd.ps2Y -= extraLinesH;
            }
            if (glyphPivotY == 0x20u)
                cmd.ps2Y -= cmd.fontPs2H;
            else if (glyphPivotY == 0x10u)
                cmd.ps2Y -= cmd.fontPs2H * 0.5f;
        }

        cmd.r = toByte(fr);
        cmd.g = toByte(fg);
        cmd.b = toByte(fb);
        cmd.a = alphaByte;
        cmd.respectHud43 = true;
        cmd.isModal = isModal;
        cmd.text = std::move(finalText);

        out.suppressOriginal = true;
        out.cmd = cmd;
        out.bridgeSeq = basara::text_bridge::enqueueCmd(std::move(cmd));
        return out.bridgeSeq != 0u;
    }

    inline bool tryPushLocalizedDraw(const uint8_t *rdram, const R5900Context *ctx)
    {
        PreparedDraw prep;
        if (!prepareLocalizedDraw(rdram, ctx, prep))
            return prep.suppressOriginal;
        basara::text_overlay::pushFrameDrawCmd(
            basara::text_overlay::DrawTextCmd{
                prep.cmd.ps2X, prep.cmd.ps2Y, prep.cmd.maxPs2W, prep.cmd.fontPs2H,
                prep.cmd.r, prep.cmd.g, prep.cmd.b, prep.cmd.a,
                prep.cmd.centered, prep.cmd.rightAligned, prep.cmd.respectHud43, prep.cmd.isModal,
                prep.cmd.text
            });
        return true;
    }
} // namespace basara::localizer
