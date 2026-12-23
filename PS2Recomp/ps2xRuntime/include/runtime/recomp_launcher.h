#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

namespace basara::recomp_launcher
{
    inline bool isActive() noexcept
    {
        const char *v = std::getenv("RECOMPLAUNCHER");
        return v && v[0] != '\0' && v[0] != '0';
    }

    inline std::filesystem::path dataDir()
    {
        const char *v = std::getenv("RECOMPLAUNCHER_DATA");
        if (!v || !*v)
            return {};
        return std::filesystem::path(v).lexically_normal();
    }

    inline bool hasDataDir() noexcept
    {
        const char *v = std::getenv("RECOMPLAUNCHER_DATA");
        return v != nullptr && v[0] != '\0';
    }

    inline std::filesystem::path dataPath(const std::filesystem::path &relativePath)
    {
        const std::filesystem::path root = dataDir();
        if (root.empty())
            return relativePath;
        return (root / relativePath).lexically_normal();
    }

    inline std::filesystem::path dataLogDir()
    {
        return dataPath("04_LOGS");
    }

    inline std::filesystem::path shaderCacheDir()
    {
        return dataPath(std::filesystem::path("cache") / "gl_shaders");
    }

    inline bool isBigPictureMode() noexcept
    {
        const char *mode = std::getenv("RECOMPLAUNCHER_MODE");
        if (!mode || !*mode)
            return false;
        std::string s(mode);
        for (char &ch : s)
        {
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>(ch - 'A' + 'a');
        }
        return s == "bigpicture" || s == "big_picture" || s == "big-picture";
    }

    inline bool shouldAutoHideConsole() noexcept
    {
        if (const char *hideCon = std::getenv("BASARA_HIDE_CONSOLE"); hideCon && *hideCon)
            return hideCon[0] == '1';
        return isActive();
    }

    // Resolve a read-only bundled asset subdirectory (e.g. "translations/strings").
    // When RECOMPLAUNCHER_DATA is active, prefer an explicit override inside {data}
    // only if it exists; otherwise keep loading bundled assets from {install} (CWD or ..).
    inline std::filesystem::path resolveBundledSubdir(const std::filesystem::path &relSubdir,
                                                      const std::filesystem::path &iniParent = {})
    {
        std::error_code ec;
        const std::filesystem::path dr = dataDir();
        if (!dr.empty())
        {
            const std::filesystem::path inData = (dr / relSubdir).lexically_normal();
            if (std::filesystem::exists(inData, ec))
                return inData;
            if (!iniParent.empty() && iniParent.lexically_normal() != dr)
            {
                const std::filesystem::path inIni = (iniParent / relSubdir).lexically_normal();
                if (std::filesystem::exists(inIni, ec))
                    return inIni;
            }
            if (std::filesystem::exists(relSubdir, ec))
                return relSubdir;
            const std::filesystem::path parentRel = (std::filesystem::path("..") / relSubdir).lexically_normal();
            if (std::filesystem::exists(parentRel, ec))
                return parentRel;
            return relSubdir;
        }
        if (!iniParent.empty())
            return (iniParent / relSubdir).lexically_normal();
        return relSubdir;
    }
} // namespace basara::recomp_launcher
