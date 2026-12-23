#pragma once

#include "runtime/basara_settings.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace basara::mods
{
    struct ModInfo
    {
        std::string folder;
        std::string name;
        std::string author;
        std::string version;
        std::string description;
        std::string language; // Empty / "*" = language-neutral; "id" or "en" = active only for that language
        int priority = 0;
        bool enabled = true;
        bool hasTextures = false;
        bool hasAfs = false;
        bool hasSubtitles = false;
        std::filesystem::path dir;
    };

    inline std::string trimCopy(const std::string &s)
    {
        size_t b = 0;
        while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b])))
            ++b;
        size_t e = s.size();
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
            --e;
        return s.substr(b, e - b);
    }

    inline std::string lowerCopy(std::string s)
    {
        for (char &ch : s)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    }

    inline std::string upperCopy(std::string s)
    {
        for (char &ch : s)
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        return s;
    }

    inline std::string stripQuotes(std::string s)
    {
        s = trimCopy(s);
        if (s.size() >= 2u && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
            return s.substr(1u, s.size() - 2u);
        return s;
    }

    inline bool parseBoolVal(const std::string &v, bool fallback)
    {
        const std::string lv = lowerCopy(stripQuotes(v));
        if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") return true;
        if (lv == "0" || lv == "false" || lv == "no" || lv == "off") return false;
        return fallback;
    }

    inline std::filesystem::path modsRootDir()
    {
        if (const char *envDir = std::getenv("BASARA_MODS_DIR"); envDir && *envDir)
            return std::filesystem::path(envDir);
        if (basara::recomp_launcher::hasDataDir())
            return basara::recomp_launcher::dataPath("mods");
        const std::filesystem::path ini = basara::settings::iniPath();
        if (ini.has_parent_path())
            return ini.parent_path() / "mods";
        return std::filesystem::path("mods");
    }

    inline std::filesystem::path bundledModsRootDir(const std::filesystem::path &primaryRoot)
    {
        if (const char *envDir = std::getenv("BASARA_MODS_DIR"); envDir && *envDir)
            return {};
        if (!basara::recomp_launcher::hasDataDir())
            return {};
        std::error_code ec;
        const std::filesystem::path candidates[] = {
            std::filesystem::path("mods"),
            (std::filesystem::path("..") / "mods").lexically_normal(),
        };
        const bool primaryExists = std::filesystem::exists(primaryRoot, ec);
        const std::filesystem::path primaryNorm = primaryRoot.lexically_normal();
        for (const auto &cand : candidates)
        {
            ec.clear();
            if (!std::filesystem::is_directory(cand, ec))
                continue;
            if (primaryExists)
            {
                std::error_code eqEc;
                if (std::filesystem::equivalent(cand, primaryRoot, eqEc) && !eqEc)
                    continue;
            }
            else if (cand.lexically_normal() == primaryNorm)
            {
                continue;
            }
            return cand;
        }
        return {};
    }

    inline std::map<std::string, bool> loadModsStateMap(const std::filesystem::path &rootDir)
    {
        std::map<std::string, bool> state;
        std::ifstream in(rootDir / "mods_state.ini");
        if (!in.is_open())
            return state;
        std::string line;
        while (std::getline(in, line))
        {
            const size_t hash = line.find_first_of("#;");
            if (hash != std::string::npos) line = line.substr(0, hash);
            line = trimCopy(line);
            if (line.empty() || line.front() == '[') continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = trimCopy(line.substr(0, eq));
            const std::string v = trimCopy(line.substr(eq + 1));
            if (!k.empty())
                state[k] = parseBoolVal(v, true);
        }
        return state;
    }

    inline bool saveModsStateMap(const std::filesystem::path &rootDir, const std::map<std::string, bool> &state)
    {
        std::error_code ec;
        std::filesystem::create_directories(rootDir, ec);
        std::ofstream out(rootDir / "mods_state.ini", std::ios::out | std::ios::trunc);
        if (!out.is_open())
            return false;
        out << "[Mods]\n";
        for (const auto &kv : state)
            out << kv.first << "=" << (kv.second ? 1 : 0) << "\n";
        out.flush();
        return true;
    }

    inline void parseModToml(const std::filesystem::path &tomlPath, ModInfo &info)
    {
        std::ifstream in(tomlPath);
        if (!in.is_open())
            return;
        std::string line;
        while (std::getline(in, line))
        {
            const size_t hash = line.find('#');
            if (hash != std::string::npos) line = line.substr(0, hash);
            line = trimCopy(line);
            if (line.empty() || line.front() == '[') continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = lowerCopy(trimCopy(line.substr(0, eq)));
            const std::string v = trimCopy(line.substr(eq + 1));
            if (k == "name") info.name = stripQuotes(v);
            else if (k == "author") info.author = stripQuotes(v);
            else if (k == "version") info.version = stripQuotes(v);
            else if (k == "description") info.description = stripQuotes(v);
            else if (k == "language") info.language = lowerCopy(stripQuotes(v));
            else if (k == "priority") info.priority = std::atoi(v.c_str());
            else if (k == "enabled") info.enabled = parseBoolVal(v, info.enabled);
        }
    }

    inline std::vector<ModInfo> listMods()
    {
        std::vector<ModInfo> mods;
        const std::filesystem::path root = modsRootDir();
        const auto stateMap = loadModsStateMap(root);

        std::vector<std::filesystem::path> scanRoots;
        scanRoots.push_back(root);
        const std::filesystem::path bundled = bundledModsRootDir(root);
        if (!bundled.empty())
            scanRoots.push_back(bundled);

        std::set<std::string> seenLower;
        for (const auto &scanRoot : scanRoots)
        {
            std::error_code ec;
            if (!std::filesystem::is_directory(scanRoot, ec))
                continue;
            for (const auto &ent : std::filesystem::directory_iterator(scanRoot, ec))
            {
                if (!ent.is_directory(ec))
                    continue;
                const std::string folder = ent.path().filename().string();
                if (folder.empty() || folder.front() == '.')
                    continue;
                const std::string key = lowerCopy(folder);
                if (!seenLower.insert(key).second)
                    continue;

                ModInfo info;
                info.folder = folder;
                info.name = folder;
                info.dir = ent.path();
                if (std::filesystem::is_regular_file(ent.path() / "mod.toml", ec))
                    parseModToml(ent.path() / "mod.toml", info);

                const auto sit = stateMap.find(folder);
                if (sit != stateMap.end())
                    info.enabled = sit->second;

                info.hasTextures = std::filesystem::is_directory(ent.path() / "textures", ec) ||
                                   std::filesystem::is_directory(ent.path() / "replacements", ec);
                info.hasAfs = std::filesystem::is_directory(ent.path() / "afs", ec);
                info.hasSubtitles = std::filesystem::is_directory(ent.path() / "translations" / "subtitles", ec);
                mods.push_back(std::move(info));
            }
        }

        std::sort(mods.begin(), mods.end(), [](const ModInfo &a, const ModInfo &b) {
            if (a.priority != b.priority)
                return a.priority > b.priority;
            return a.folder < b.folder;
        });
        return mods;
    }

    inline bool setModEnabled(const std::string &folder, bool en)
    {
        const std::filesystem::path root = modsRootDir();
        auto stateMap = loadModsStateMap(root);
        stateMap[folder] = en;
        const bool ok = saveModsStateMap(root, stateMap);
        basara::settings::requestModsReload();
        return ok;
    }

    inline bool modMatchesLanguage(const ModInfo &info, const char *langCode)
    {
        const std::string spec = lowerCopy(trimCopy(info.language));
        if (spec.empty() || spec == "*" || spec == "all")
            return true;
        if (!langCode || !*langCode)
            return false;
        const std::string target = lowerCopy(trimCopy(langCode));
        size_t pos = 0;
        while (pos <= spec.size())
        {
            const size_t sep = spec.find_first_of(",; ", pos);
            const size_t end = (sep == std::string::npos) ? spec.size() : sep;
            const std::string tok = trimCopy(spec.substr(pos, end - pos));
            if (tok == "*" || tok == "all" || (!tok.empty() && tok == target))
                return true;
            if (sep == std::string::npos)
                break;
            pos = sep + 1;
        }
        return false;
    }

    inline std::vector<std::filesystem::path> activeTextureDirs()
    {
        std::vector<std::filesystem::path> out;
        if (!basara::settings::modsEnabled())
            return out;
        const char *langCode = basara::settings::textLanguageCode();
        std::error_code ec;
        for (const auto &m : listMods())
        {
            if (!m.enabled || !modMatchesLanguage(m, langCode)) continue;
            if (std::filesystem::is_directory(m.dir / "textures", ec))
                out.push_back(m.dir / "textures");
            if (std::filesystem::is_directory(m.dir / "replacements", ec))
                out.push_back(m.dir / "replacements");
        }
        return out;
    }

    inline bool parseFidStem(const std::string &stem, uint32_t &fidOut)
    {
        if (stem.empty())
            return false;
        const char *begin = stem.c_str();
        char *end = nullptr;
        unsigned long val = 0;
        if (stem.size() > 2 && stem[0] == '0' && (stem[1] == 'x' || stem[1] == 'X'))
            val = std::strtoul(begin, &end, 16);
        else
            val = std::strtoul(begin, &end, 10);
        if (end == begin || (end && *end != '\0' && *end != '_'))
            return false;
        fidOut = static_cast<uint32_t>(val);
        return true;
    }

    inline std::vector<std::pair<uint32_t, std::filesystem::path>> getArchiveOverrides(const std::string &archiveUpperStem)
    {
        std::vector<std::pair<uint32_t, std::filesystem::path>> out;
        if (!basara::settings::modsEnabled() || archiveUpperStem.empty())
            return out;

        const std::string targetUpper = upperCopy(archiveUpperStem);
        std::map<uint32_t, std::filesystem::path> winnerByFid;
        std::error_code ec;
        for (const auto &m : listMods())
        {
            if (!m.enabled) continue;
            const std::filesystem::path afsRoot = m.dir / "afs";
            if (!std::filesystem::is_directory(afsRoot, ec)) continue;
            for (const auto &sub : std::filesystem::directory_iterator(afsRoot, ec))
            {
                if (!sub.is_directory(ec)) continue;
                if (upperCopy(sub.path().filename().string()) != targetUpper) continue;
                for (const auto &f : std::filesystem::directory_iterator(sub.path(), ec))
                {
                    if (!f.is_regular_file(ec)) continue;
                    uint32_t fid = 0u;
                    if (parseFidStem(f.path().stem().string(), fid))
                    {
                        winnerByFid.emplace(fid, f.path()); // highest-priority mod wins
                    }
                }
            }
        }
        for (auto &kv : winnerByFid)
            out.push_back(std::move(kv));
        return out;
    }

    inline std::vector<std::filesystem::path> activeSubtitleFiles(const char *langCode)
    {
        std::vector<std::filesystem::path> out;
        if (!basara::settings::modsEnabled() || !langCode || !*langCode)
            return out;
        std::error_code ec;
        const std::string fileName = std::string(langCode) + ".json";
        for (const auto &m : listMods())
        {
            if (!m.enabled || !modMatchesLanguage(m, langCode)) continue;
            const std::filesystem::path p = m.dir / "translations" / "subtitles" / fileName;
            if (std::filesystem::is_regular_file(p, ec))
                out.push_back(p);
        }
        return out;
    }
} // namespace basara::mods
