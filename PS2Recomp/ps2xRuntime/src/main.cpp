#include "ps2_runtime.h"
#include "games_database.h"
#include "runtime/basara_settings.h"
#include "runtime/gs/gs_dump.h"
#include "runtime/bug_catcher.h"
#include "runtime/recomp_launcher.h"
#include "lib/Kernel/Stubs/Helpers/ISO9660.h"
#if defined(PS2X_ENABLE_DEBUG_UI) && !defined(PLATFORM_VITA)
#include "ps2_debug_panel.h"
#endif

#ifdef _DEBUG
#include "ps2_log.h"
#endif

#include <iostream>
#include <string>
#include <filesystem>
#include <exception>
#include <algorithm>
#include <cstdlib>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOGDI
#define NOGDI
#endif
#ifndef NOUSER
#define NOUSER
#endif
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <io.h>

extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

#if defined(__ANDROID__)
#include <android/log.h>
#include <unistd.h>
#include <thread>
#include <cstdio>
#include <cstring>
#endif

namespace
{
#if defined(__ANDROID__)
    int g_logcatPipeFds[2]{-1, -1};
    std::thread g_logcatThread;

    void stopLogcatRedirect()
    {
        std::fflush(stdout);
        std::fflush(stderr);
        close(STDOUT_FILENO);
        close(STDERR_FILENO);
        if (g_logcatPipeFds[1] >= 0)
        {
            close(g_logcatPipeFds[1]);
            g_logcatPipeFds[1] = -1;
        }
        if (g_logcatThread.joinable())
        {
            g_logcatThread.join();
        }
    }

    void redirectStdioToLogcat()
    {
        if (pipe(g_logcatPipeFds) != 0)
        {
            return;
        }

        setvbuf(stdout, nullptr, _IOLBF, 0);
        setvbuf(stderr, nullptr, _IONBF, 0);
        dup2(g_logcatPipeFds[1], STDOUT_FILENO);
        dup2(g_logcatPipeFds[1], STDERR_FILENO);

        g_logcatThread = std::thread([]()
                                     {
                                         FILE *reader = fdopen(g_logcatPipeFds[0], "r");
                                         if (!reader)
                                         {
                                             return;
                                         }
                                         char line[1024];
                                         while (fgets(line, sizeof(line), reader))
                                         {
                                             size_t len = std::strlen(line);
                                             if (len > 0 && line[len - 1] == '\n')
                                             {
                                                 line[len - 1] = '\0';
                                             }
                                             __android_log_write(ANDROID_LOG_INFO, "ps2x", line);
                                         }
                                         fclose(reader);
                                         g_logcatPipeFds[0] = -1;
                                     });
        if (std::atexit(stopLogcatRedirect) != 0)
        {
            close(STDOUT_FILENO);
            close(STDERR_FILENO);
            close(g_logcatPipeFds[1]);
            g_logcatPipeFds[1] = -1;
            if (g_logcatThread.joinable())
            {
                g_logcatThread.join();
            }
        }
    }
#endif

#if defined(_WIN32)
    std::atomic<bool> g_win32CrashReported{false};
    std::atomic<bool> g_win32TerminateReported{false};
    std::terminate_handler g_prevTerminate = nullptr;
    LPTOP_LEVEL_EXCEPTION_FILTER g_prevUnhandledFilter = nullptr;

    bool isFatalWin32Exception(DWORD code)
    {
        switch (code)
        {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_INT_OVERFLOW:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        case EXCEPTION_DATATYPE_MISALIGNMENT:
        case EXCEPTION_FLT_DIVIDE_BY_ZERO:
        case EXCEPTION_FLT_OVERFLOW:
        case EXCEPTION_FLT_UNDERFLOW:
        case EXCEPTION_FLT_INEXACT_RESULT:
        case EXCEPTION_FLT_INVALID_OPERATION:
            return true;
        default:
            return false;
        }
    }

    void formatModuleOffset(std::uintptr_t addr, char *out, std::size_t cap)
    {
        HMODULE mod = nullptr;
        if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 reinterpret_cast<LPCWSTR>(addr), &mod) &&
            mod != nullptr)
        {
            wchar_t wpath[MAX_PATH];
            const DWORD n = ::GetModuleFileNameW(mod, wpath, MAX_PATH);
            if (n != 0 && n < MAX_PATH)
            {
                const wchar_t *base = wpath + n;
                while (base > wpath && base[-1] != L'\\' && base[-1] != L'/')
                    --base;
                char narrow[MAX_PATH];
                const int m = ::WideCharToMultiByte(CP_UTF8, 0, base, -1, narrow, MAX_PATH, nullptr, nullptr);
                std::snprintf(out, cap, "%s+0x%llx", m > 0 ? narrow : "?",
                              static_cast<unsigned long long>(addr - reinterpret_cast<std::uintptr_t>(mod)));
                return;
            }
        }
        std::snprintf(out, cap, "0x%llx", static_cast<unsigned long long>(addr));
    }

    HANDLE openCrashLogFile()
    {
        const std::filesystem::path logDir = basara::recomp_launcher::dataLogDir();
        std::error_code ec;
        std::filesystem::create_directories(logDir, ec);
        const std::filesystem::path crashLogPath = logDir / "crash.log";
        HANDLE h = ::CreateFileW(crashLogPath.wstring().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            const std::filesystem::path fallback = basara::recomp_launcher::dataPath("crash.log");
            h = ::CreateFileW(fallback.wstring().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        }
        return h;
    }

    void writeCrashLine(HANDLE logHandle, const char *text)
    {
        const DWORD len = static_cast<DWORD>(std::strlen(text));
        if (logHandle != INVALID_HANDLE_VALUE)
        {
            DWORD written = 0;
            ::WriteFile(logHandle, text, len, &written, nullptr);
        }
        ::_write(2, text, static_cast<unsigned>(len));
    }

    void writeCrashFrames(HANDLE logHandle)
    {
        void *frames[32];
        const USHORT count = ::CaptureStackBackTrace(0, 32, frames, nullptr);
        for (USHORT i = 0; i < count; ++i)
        {
            char where[512];
            formatModuleOffset(reinterpret_cast<std::uintptr_t>(frames[i]), where, sizeof(where));
            char line[576];
            std::snprintf(line, sizeof(line), "[basara] crash: #%u %s\n", static_cast<unsigned>(i), where);
            writeCrashLine(logHandle, line);
        }
    }

    struct MinidumpExInfo
    {
        DWORD ThreadId;
        EXCEPTION_POINTERS *ExceptionPointers;
        BOOL ClientPointers;
    };

    void writeWin32Minidump(EXCEPTION_POINTERS *info)
    {
        HMODULE dbgHelp = ::LoadLibraryA("DbgHelp.dll");
        if (!dbgHelp)
            return;
        using MiniDumpWriteDumpFn = BOOL(WINAPI *)(HANDLE, DWORD, HANDLE, DWORD, const MinidumpExInfo *, const void *, const void *);
        auto fn = reinterpret_cast<MiniDumpWriteDumpFn>(::GetProcAddress(dbgHelp, "MiniDumpWriteDump"));
        if (fn)
        {
            const std::filesystem::path logDir = basara::recomp_launcher::dataLogDir();
            std::error_code ec;
            std::filesystem::create_directories(logDir, ec);
            char dmpName[64];
            const DWORD pid = ::GetCurrentProcessId();
            std::snprintf(dmpName, sizeof(dmpName), "crash_%lu.dmp", static_cast<unsigned long>(pid));
            const std::filesystem::path dmpPath = logDir / dmpName;
            HANDLE hDmp = ::CreateFileW(dmpPath.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hDmp != INVALID_HANDLE_VALUE)
            {
                MinidumpExInfo mdei{::GetCurrentThreadId(), info, FALSE};
                fn(::GetCurrentProcess(), pid, hDmp, 0 /* MiniDumpNormal */, info ? &mdei : nullptr, nullptr, nullptr);
                ::FlushFileBuffers(hDmp);
                ::CloseHandle(hDmp);
            }
        }
        ::FreeLibrary(dbgHelp);
    }

    bool computeFileSha256Win32(const std::string &path, std::string &hexOut)
    {
        hexOut.clear();
        HMODULE bcrypt = ::LoadLibraryA("bcrypt.dll");
        if (!bcrypt)
            return false;
        using AlgHandle = void *;
        using HashHandle = void *;
        using OpenAlgFn = long(WINAPI *)(AlgHandle *, const wchar_t *, const wchar_t *, unsigned long);
        using CloseAlgFn = long(WINAPI *)(AlgHandle, unsigned long);
        using CreateHashFn = long(WINAPI *)(AlgHandle, HashHandle *, unsigned char *, unsigned long, unsigned char *, unsigned long, unsigned long);
        using HashDataFn = long(WINAPI *)(HashHandle, unsigned char *, unsigned long, unsigned long);
        using FinishHashFn = long(WINAPI *)(HashHandle, unsigned char *, unsigned long, unsigned long);
        using DestroyHashFn = long(WINAPI *)(HashHandle);

        auto pOpenAlg = reinterpret_cast<OpenAlgFn>(::GetProcAddress(bcrypt, "BCryptOpenAlgorithmProvider"));
        auto pCloseAlg = reinterpret_cast<CloseAlgFn>(::GetProcAddress(bcrypt, "BCryptCloseAlgorithmProvider"));
        auto pCreateHash = reinterpret_cast<CreateHashFn>(::GetProcAddress(bcrypt, "BCryptCreateHash"));
        auto pHashData = reinterpret_cast<HashDataFn>(::GetProcAddress(bcrypt, "BCryptHashData"));
        auto pFinishHash = reinterpret_cast<FinishHashFn>(::GetProcAddress(bcrypt, "BCryptFinishHash"));
        auto pDestroyHash = reinterpret_cast<DestroyHashFn>(::GetProcAddress(bcrypt, "BCryptDestroyHash"));

        bool ok = false;
        if (pOpenAlg && pCloseAlg && pCreateHash && pHashData && pFinishHash && pDestroyHash)
        {
            AlgHandle alg = nullptr;
            HashHandle hash = nullptr;
            if (pOpenAlg(&alg, L"SHA256", nullptr, 0) >= 0 &&
                pCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) >= 0)
            {
                std::FILE *f = std::fopen(path.c_str(), "rb");
                if (f)
                {
                    unsigned char buf[16384];
                    size_t n = 0;
                    bool hashOk = true;
                    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
                    {
                        if (pHashData(hash, buf, static_cast<unsigned long>(n), 0) < 0)
                        {
                            hashOk = false;
                            break;
                        }
                    }
                    std::fclose(f);
                    unsigned char digest[32]{};
                    if (hashOk && pFinishHash(hash, digest, 32, 0) >= 0)
                    {
                        static const char kHex[] = "0123456789abcdef";
                        hexOut.resize(64);
                        for (size_t i = 0; i < 32; ++i)
                        {
                            hexOut[i * 2] = kHex[(digest[i] >> 4) & 0xF];
                            hexOut[i * 2 + 1] = kHex[digest[i] & 0xF];
                        }
                        ok = true;
                    }
                }
            }
            if (hash)
                pDestroyHash(hash);
            if (alg)
                pCloseAlg(alg, 0);
        }
        ::FreeLibrary(bcrypt);
        return ok;
    }

    void reportWin32Seh(DWORD code, std::uintptr_t faultAddr, EXCEPTION_POINTERS *info = nullptr)
    {
        bool expected = false;
        if (!g_win32CrashReported.compare_exchange_strong(expected, true))
            return;
        HANDLE logHandle = openCrashLogFile();
        char where[512];
        formatModuleOffset(faultAddr, where, sizeof(where));
        char line[576];
        std::snprintf(line, sizeof(line), "[basara] crash: exception 0x%08lX at %s thread %lu\n",
                      static_cast<unsigned long>(code), where, static_cast<unsigned long>(::GetCurrentThreadId()));
        writeCrashLine(logHandle, line);
        writeCrashFrames(logHandle);
        writeWin32Minidump(info);
        if (logHandle != INVALID_HANDLE_VALUE)
        {
            ::FlushFileBuffers(logHandle);
            ::CloseHandle(logHandle);
        }
        ps2x::bug_catcher::flushEmergencyCrashBundle("win32-seh", line);
    }

    LONG CALLBACK win32VectoredHandler(EXCEPTION_POINTERS *info)
    {
        if (info != nullptr && info->ExceptionRecord != nullptr &&
            isFatalWin32Exception(info->ExceptionRecord->ExceptionCode))
        {
            reportWin32Seh(info->ExceptionRecord->ExceptionCode,
                           reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress),
                           info);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    LONG WINAPI win32UnhandledFilter(EXCEPTION_POINTERS *info)
    {
        if (info != nullptr && info->ExceptionRecord != nullptr)
        {
            reportWin32Seh(info->ExceptionRecord->ExceptionCode,
                           reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress),
                           info);
        }
        if (g_prevUnhandledFilter != nullptr)
            g_prevUnhandledFilter(info);
        return EXCEPTION_EXECUTE_HANDLER;
    }
#endif

    void setupTerminateLogger() // to help on release build crashs
    {
#if defined(_WIN32)
        g_prevUnhandledFilter = ::SetUnhandledExceptionFilter(&win32UnhandledFilter);
        ::AddVectoredExceptionHandler(1 /* first */, &win32VectoredHandler);
        g_prevTerminate =
#endif
        std::set_terminate([]()
                           {
#if defined(_WIN32)
                               bool expected = false;
                               const bool firstReport = g_win32TerminateReported.compare_exchange_strong(expected, true);
                               HANDLE logHandle = firstReport ? openCrashLogFile() : INVALID_HANDLE_VALUE;
                               if (firstReport)
                               {
                                   char line[128];
                                   std::snprintf(line, sizeof(line), "[basara] crash: std::terminate called, thread %lu\n",
                                                 static_cast<unsigned long>(::GetCurrentThreadId()));
                                   writeCrashLine(logHandle, line);
                               }
#endif
                               std::cerr << "[terminate] unhandled exception" << std::endl;
                               const std::exception_ptr ep = std::current_exception();
                               if (ep)
                               {
                                   try
                                   {
                                       std::rethrow_exception(ep);
                                   }
                                   catch (const std::system_error &e)
                                   {
                                       std::cerr << "[terminate] std::system_error code=" << e.code().value()
                                                 << " category=" << e.code().category().name()
                                                 << " message=" << e.what() << std::endl;
                                   }
                                   catch (const std::exception &e)
                                   {
                                       std::cerr << "[terminate] std::exception: " << e.what() << std::endl;
                                   }
                                   catch (...)
                                   {
                                       std::cerr << "[terminate] non-std exception" << std::endl;
                                   }
                               }
#if defined(_WIN32)
                               if (firstReport)
                               {
                                   writeCrashFrames(logHandle);
                                   if (logHandle != INVALID_HANDLE_VALUE)
                                   {
                                       ::FlushFileBuffers(logHandle);
                                       ::CloseHandle(logHandle);
                                   }
                               }
#endif
                               ps2x::bug_catcher::flushEmergencyCrashBundle("std-terminate", "unhandled exception");
                               std::abort(); });
    }

    std::string normalizeGameId(const std::string &folderName)
    {
        std::string result = folderName;

        size_t underscore = result.find('_');
        if (underscore != std::string::npos)
            result[underscore] = '-';

        size_t dot = result.find('.');
        if (dot != std::string::npos)
            result.erase(dot, 1);

        std::ranges::transform(result, result.begin(), [](unsigned char character)
                               { return static_cast<char>(std::toupper(character)); });

        return result;
    }

    bool hasElfMagic(const std::filesystem::path &path)
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
            return false;
        std::ifstream in(path, std::ios::binary);
        char magic[4]{};
        return static_cast<bool>(in.read(magic, 4)) &&
               magic[0] == 0x7F && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F';
    }

    std::filesystem::path findElfInDirectory(const std::filesystem::path &dir)
    {
        std::error_code ec;
        if (dir.empty() || !std::filesystem::is_directory(dir, ec))
            return {};
        const char *directNames[] = {"SLPM_668.48", "slpm_668.48"};
        for (const char *name : directNames)
        {
            const std::filesystem::path cand = dir / name;
            if (std::filesystem::is_regular_file(cand, ec))
                return cand;
        }
        for (const auto &ent : std::filesystem::directory_iterator(dir, ec))
        {
            if (ec || !ent.is_regular_file(ec))
                continue;
            std::string fn = ent.path().filename().string();
            std::ranges::transform(fn, fn.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (fn == "slpm_668.48")
                return ent.path();
        }
        return {};
    }

    std::filesystem::path currentProcessExeDir(const char *argv0)
    {
#if defined(_WIN32)
        wchar_t exeBuf[MAX_PATH]{};
        const DWORD n = ::GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
        if (n > 0 && n < MAX_PATH)
            return std::filesystem::path(exeBuf).parent_path();
#endif
        if (argv0 && *argv0)
            return std::filesystem::path(argv0).parent_path();
        return {};
    }

    struct IsoBootInfo
    {
        std::filesystem::path isoPath;
        std::string boot2Path;
    };

    IsoBootInfo g_isoBootInfo;

    std::filesystem::path findUnpackedRecompGameElf(const char *argv0)
    {
        std::error_code ec;
        const std::filesystem::path cwd = std::filesystem::current_path(ec);
        const std::filesystem::path exeDir = currentProcessExeDir(argv0);
        const std::filesystem::path rlData = basara::recomp_launcher::dataDir();

        const std::filesystem::path candidates[] = {
            cwd / "game",
            cwd / "game-files",
            exeDir / "game",
            exeDir.empty() ? std::filesystem::path() : (exeDir.parent_path() / "game"),
            exeDir.empty() ? std::filesystem::path() : (exeDir.parent_path() / "game-files"),
            rlData.empty() ? std::filesystem::path() : (rlData / "game"),
            rlData.empty() ? std::filesystem::path() : (rlData / "game-files"),
        };
        for (const auto &dir : candidates)
        {
            if (dir.empty())
                continue;
            const std::filesystem::path elf = findElfInDirectory(dir);
            if (!elf.empty())
                return elf;
        }
        return {};
    }

    IsoBootInfo extractIsoBootInfo(const std::filesystem::path &isoPath)
    {
        IsoBootInfo info;
        info.isoPath = isoPath;

        try
        {
            auto reader = ps2_stubs::iso9660::createFileReader(isoPath);
            std::map<std::string, ps2_stubs::iso9660::FileEntry> files;
            uint32_t rootLbn, rootSize;

            if (!ps2_stubs::iso9660::parseVolume(reader, files, rootLbn, rootSize))
            {
                std::cerr << "[ISO] Failed to parse ISO9660 volume" << std::endl;
                return info;
            }

            info.boot2Path = ps2_stubs::iso9660::findBoot2Path(reader, files);
            if (info.boot2Path.empty())
            {
                std::cerr << "[ISO] BOOT2 not found in SYSTEM.CNF" << std::endl;
            }
            else
            {
                std::cout << "[ISO] Found BOOT2: " << info.boot2Path << std::endl;
            }
        }
        catch (const std::exception &e)
        {
            std::cerr << "[ISO] Error parsing ISO: " << e.what() << std::endl;
        }

        return info;
    }

    std::filesystem::path getExecutablePath(int argc, char *argv[], const std::string &cliGamePath, const std::string &positionalPath)
    {
        const std::string chosen = !cliGamePath.empty() ? cliGamePath : positionalPath;
        if (!chosen.empty())
        {
            std::error_code ec;
            const std::filesystem::path raw(chosen);
            if (std::filesystem::is_directory(raw, ec))
            {
                if (const auto elf = findElfInDirectory(raw); !elf.empty())
                {
                    std::cout << "Using extracted game directory: " << raw << std::endl;
                    return elf;
                }
                if (const auto subElf = findElfInDirectory(raw / "game"); !subElf.empty())
                {
                    std::cout << "Using extracted game directory: " << (raw / "game") << std::endl;
                    return subElf;
                }
                throw std::runtime_error("SLPM_668.48 was not found inside game directory: " + chosen);
            }

            std::string ext = raw.extension().string();
            std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            
            // Handle .iso files
            if (ext == ".iso")
            {
                std::cout << "Opening ISO9660 image: " << raw << std::endl;
                IsoBootInfo bootInfo = extractIsoBootInfo(raw);
                
                // Store ISO path in runtime (will be set later in main)
                g_isoBootInfo = bootInfo;
                
                // For now, return a marker path; will be resolved after runtime init
                return raw;
            }
            
            if (ext == ".chd")
            {
                std::cerr << "[main] CHD support not yet implemented. Use ISO or extracted files." << std::endl;
                if (const auto unpacked = findUnpackedRecompGameElf(argc > 0 ? argv[0] : nullptr); !unpacked.empty())
                {
                    std::cout << "Using extracted game directory for disc input: " << unpacked.parent_path() << std::endl;
                    return unpacked;
                }
                throw std::runtime_error("CHD format not yet supported. Use ISO or extracted files.");
            }
            
            if (std::filesystem::is_regular_file(raw, ec) && !hasElfMagic(raw))
            {
                if (const auto unpacked = findUnpackedRecompGameElf(argc > 0 ? argv[0] : nullptr); !unpacked.empty())
                {
                    std::cout << "Using extracted game directory for disc input: " << unpacked.parent_path() << std::endl;
                    return unpacked;
                }
            }

            std::cout << "Using argv boot path" << std::endl;
            return raw;
        }
        if (basara::recomp_launcher::isActive())
        {
            if (const auto unpacked = findUnpackedRecompGameElf(argc > 0 ? argv[0] : nullptr); !unpacked.empty())
            {
                std::cout << "Using RecompLauncher extracted game directory: " << unpacked.parent_path() << std::endl;
                return unpacked;
            }
        }
#if defined(PS2X_DEFAULT_BOOT_ELF)
        std::cout << "Using default boot file" << std::endl;
        const std::filesystem::path configuredPath = std::filesystem::path(PS2X_DEFAULT_BOOT_ELF);
#if defined(PLATFORM_VITA)
        return configuredPath;
#endif
        if (configuredPath.is_absolute())
        {
            return configuredPath;
        }
        return (std::filesystem::current_path() / configuredPath).lexically_normal();
#else
        throw std::runtime_error("Unable to determine executable path. Pass the guest ELF or --game <path> or define PS2X_DEFAULT_BOOT_ELF.");
#endif
    }
}

int main(int argc, char *argv[])
{
#if defined(_WIN32)
    if (HMODULE shell32 = ::LoadLibraryW(L"shell32.dll"))
    {
        using SetAumidFn = HRESULT(WINAPI *)(PCWSTR);
        if (auto pSetAumid = reinterpret_cast<SetAumidFn>(::GetProcAddress(shell32, "SetCurrentProcessExplicitAppUserModelID")))
        {
            pSetAumid(L"capcom.sengokubasara2.heroes.game");
        }
        ::FreeLibrary(shell32);
    }
    if (basara::recomp_launcher::shouldAutoHideConsole())
    {
        HMODULE k32 = ::GetModuleHandleW(L"kernel32.dll");
        HMODULE u32 = ::LoadLibraryW(L"user32.dll");
        using GetConWinFn = HWND(WINAPI *)();
        using ShowWinFn = BOOL(WINAPI *)(HWND, int);
        auto pGetCon = k32 ? reinterpret_cast<GetConWinFn>(::GetProcAddress(k32, "GetConsoleWindow")) : nullptr;
        auto pShowWin = u32 ? reinterpret_cast<ShowWinFn>(::GetProcAddress(u32, "ShowWindow")) : nullptr;
        if (pGetCon && pShowWin)
        {
            if (HWND hc = pGetCon())
            {
                pShowWin(hc, 0 /* SW_HIDE */);
            }
        }
        if (u32)
            ::FreeLibrary(u32);
    }
#endif
#if defined(__ANDROID__)
    redirectStdioToLogcat();
#endif
    setupTerminateLogger();

    try
    {
        ps2x::gs_dump::ReplayConfig replayCfg{};
        std::string cliGamePath;
        std::string positionalGamePath;
        for (int i = 1; i < argc; ++i)
        {
            const std::string arg = argv[i] ? argv[i] : "";
            if (arg == "--game")
            {
                if (i + 1 >= argc || !argv[i + 1] || argv[i + 1][0] == '\0')
                {
                    std::cerr << "[game] Error: --game requires a file or directory path" << std::endl;
                    return 1;
                }
                cliGamePath = argv[++i];
            }
            else if (arg.rfind("--game=", 0) == 0)
            {
                cliGamePath = arg.substr(7);
                if (cliGamePath.empty())
                {
                    std::cerr << "[game] Error: --game requires a file or directory path" << std::endl;
                    return 1;
                }
            }
            else if (arg == "--gs-replay")
            {
                if (i + 1 >= argc || !argv[i + 1] || argv[i + 1][0] == '\0')
                {
                    std::cerr << "[gs-replay] Error: --gs-replay requires a .gs file path" << std::endl;
                    return 1;
                }
                replayCfg.enabled = true;
                replayCfg.filePath = argv[++i];
            }
            else if (arg.rfind("--gs-replay=", 0) == 0)
            {
                replayCfg.enabled = true;
                replayCfg.filePath = arg.substr(12);
                if (replayCfg.filePath.empty())
                {
                    std::cerr << "[gs-replay] Error: --gs-replay requires a .gs file path" << std::endl;
                    return 1;
                }
            }
            else if (arg == "--gs-loop")
            {
                replayCfg.loop = true;
            }
            else if (arg == "--gs-no-loop")
            {
                replayCfg.loop = false;
            }
            else if (arg == "--gs-step")
            {
                replayCfg.startPaused = true;
            }
            else if (arg == "--gs-frames" && i + 1 < argc && argv[i + 1])
            {
                const unsigned long n = std::strtoul(argv[++i], nullptr, 10);
                if (n > 0ul)
                    replayCfg.exitAfterFrames = static_cast<uint32_t>(n);
            }
            else if (!arg.empty() && arg[0] != '-' && positionalGamePath.empty())
            {
                positionalGamePath = arg;
            }
        }

        std::string filePathStr;
        std::string windowTitle = "Sengoku Basara 2: Heroes";
        if (replayCfg.enabled)
        {
            ps2x::gs_dump::DumpData probeDump{};
            std::string loadError;
            if (!ps2x::gs_dump::loadDumpFile(std::filesystem::path(replayCfg.filePath), probeDump, loadError))
            {
                std::cerr << "[gs-replay] Error: " << loadError << std::endl;
                std::cerr.flush();
                return 1;
            }
            ps2x::gs_dump::configureReplay(replayCfg);
            windowTitle += " — GS Replay | " + std::filesystem::path(replayCfg.filePath).filename().string();
        }
        else
        {
            std::filesystem::path pathObj = getExecutablePath(argc, argv, cliGamePath, positionalGamePath);

            // Check if ISO mode and extract ELF path
            bool isIsoMode = false;
            std::string boot2Path;
            std::filesystem::path isoBootTempDir;
            std::string elfName = pathObj.filename().string();
            if (!g_isoBootInfo.boot2Path.empty() && std::filesystem::exists(g_isoBootInfo.isoPath))
            {
                isIsoMode = true;
                boot2Path = g_isoBootInfo.boot2Path;
                std::cout << "[ISO] Will load " << boot2Path << " from " << g_isoBootInfo.isoPath << std::endl;

                auto reader = ps2_stubs::iso9660::createFileReader(g_isoBootInfo.isoPath);
                std::map<std::string, ps2_stubs::iso9660::FileEntry> files;
                uint32_t rootLbn = 0u, rootSize = 0u;
                if (!ps2_stubs::iso9660::parseVolume(reader, files, rootLbn, rootSize))
                {
                    throw std::runtime_error("Failed to parse ISO volume for extraction");
                }

                std::error_code ec;
                std::filesystem::path sysTemp = std::filesystem::temp_directory_path(ec);
                if (ec || sysTemp.empty())
                    sysTemp = std::filesystem::current_path(ec);
                isoBootTempDir = sysTemp / "basara2_iso_boot";
                std::filesystem::create_directories(isoBootTempDir, ec);

                const std::string normBoot = ps2_stubs::iso9660::normalizePath(boot2Path);
                std::string relBoot = normBoot;
                while (!relBoot.empty() && relBoot.front() == '\\')
                    relBoot.erase(relBoot.begin());
                std::string bootLeaf = std::filesystem::path(relBoot).filename().string();
                if (bootLeaf.empty())
                    bootLeaf = "SLPM_668.48";

                const std::filesystem::path tempElf = isoBootTempDir / bootLeaf;
                ps2_stubs::iso9660::FileEntry bootEntry{};
                const bool haveBootEntry = ps2_stubs::iso9660::lookupFile(files, boot2Path, bootEntry);
                const uint64_t existingSize = std::filesystem::is_regular_file(tempElf, ec) ? std::filesystem::file_size(tempElf, ec) : 0ull;
                if (!haveBootEntry || existingSize != bootEntry.sizeBytes || existingSize == 0ull)
                {
                    if (!ps2_stubs::iso9660::extractFile(reader, files, boot2Path, tempElf))
                    {
                        throw std::runtime_error("Failed to extract BOOT2 ELF from ISO: " + boot2Path);
                    }
                }
                const std::filesystem::path tempCnf = isoBootTempDir / "SYSTEM.CNF";
                ps2_stubs::iso9660::FileEntry cnfEntry{};
                if (ps2_stubs::iso9660::lookupFile(files, "\\SYSTEM.CNF", cnfEntry) &&
                    (!std::filesystem::is_regular_file(tempCnf, ec) || std::filesystem::file_size(tempCnf, ec) != cnfEntry.sizeBytes))
                {
                    (void)ps2_stubs::iso9660::extractFile(reader, files, "\\SYSTEM.CNF", tempCnf);
                }

                filePathStr = tempElf.string();
                elfName = bootLeaf;
            }
            else
            {
                filePathStr = pathObj.string();
            }

            std::string normalizedId = normalizeGameId(elfName);

            const char *gameName = getGameName(normalizedId);

#if !defined(PLATFORM_VITA)
            if (normalizedId == "SLPM-66848")
            {
                windowTitle = "Sengoku Basara 2: Heroes";
            }
            else if (gameName)
            {
                windowTitle = std::string(gameName);
            }
            else
#endif
            {
                windowTitle = elfName;
            }
        }

        PS2Runtime runtime;
#if defined(PS2X_ENABLE_DEBUG_UI) && !defined(PLATFORM_VITA)
        // This hook is to prevent leak rlimgui deps to recompiler etc
        PS2DebugPanel debugPanel;
        debugPanel.setVisible(false); // Press F1 to toggle Runtime Debugger overlay.
        runtime.setDebugUiCallbacks(
            [](PS2Runtime &rt, void *userData)
            {
                (void)rt;
                static_cast<PS2DebugPanel *>(userData)->initialize();
            },
            [](PS2Runtime &rt, void *userData)
            {
                static_cast<PS2DebugPanel *>(userData)->draw(rt);
            },
            [](PS2Runtime &rt, void *userData)
            {
                (void)rt;
                static_cast<PS2DebugPanel *>(userData)->shutdown();
            },
            &debugPanel);
#endif
        if (!runtime.initialize(windowTitle.c_str()))
        {
            std::cerr << "Failed to initialize PS2 runtime" << std::endl;
            return 1;
        }

        if (!replayCfg.enabled)
        {
#if defined(_WIN32)
            {
                static constexpr const char *kExpectedSlpm66848Sha256 =
                    "f17da9ecb78e724475d38f20a87fe387d20b01ae3a7d544241acb6603c6232a4";
                std::string actualSha;
                if (computeFileSha256Win32(filePathStr, actualSha))
                {
                    if (actualSha == kExpectedSlpm66848Sha256)
                    {
                        std::fprintf(stderr, "[elf-verify] MATCH sha256=%s\n", actualSha.c_str());
                    }
                    else
                    {
                        std::fprintf(stderr, "[elf-verify] WARN expected=%s actual=%s path=%s\n",
                                     kExpectedSlpm66848Sha256, actualSha.c_str(), filePathStr.c_str());
                        if (const char *strict = std::getenv("BASARA_STRICT_ELF_SHA256");
                            strict && strict[0] != '\0' && strict[0] != '0')
                        {
                            std::cerr << "[elf-verify] Aborting because BASARA_STRICT_ELF_SHA256=1" << std::endl;
                            return 1;
                        }
                    }
                }
            }
#endif
            if (!runtime.loadELF(filePathStr))
            {
                std::cerr << "Failed to load ELF file: " << filePathStr << std::endl;
                return 1;
            }

            if (!g_isoBootInfo.boot2Path.empty() && std::filesystem::exists(g_isoBootInfo.isoPath))
            {
                std::cout << "[ISO] Configuring runtime direct ISO streaming: " << g_isoBootInfo.isoPath << std::endl;
                PS2Runtime::IoPaths paths = PS2Runtime::getIoPaths();
                paths.cdImage = g_isoBootInfo.isoPath;
                paths.hostRoot = g_isoBootInfo.isoPath.parent_path();
                if (!basara::recomp_launcher::hasDataDir())
                {
                    std::error_code mcEc;
                    std::filesystem::path saveBase;
                    const std::filesystem::path ini(basara::settings::iniPath());
                    if (ini.has_parent_path() && !ini.parent_path().empty())
                    {
                        saveBase = ini.parent_path();
                    }
                    else
                    {
                        const std::filesystem::path cwd = std::filesystem::current_path(mcEc);
                        const std::filesystem::path exeDir = currentProcessExeDir(argc > 0 ? argv[0] : nullptr);
                        if (!cwd.empty() && std::filesystem::exists(cwd / "mc0", mcEc))
                            saveBase = cwd;
                        else if (!exeDir.empty() && exeDir.filename() == "bin")
                            saveBase = exeDir.parent_path();
                        else if (!cwd.empty())
                            saveBase = cwd;
                    }
                    if (!saveBase.empty())
                        paths.mcRoot = saveBase / "mc0";
                }
                PS2Runtime::setIoPaths(paths);
            }
        }

        runtime.run();

#ifdef _DEBUG
        ps2_log::print_saved_location();
#endif
        std::cout.flush();
        std::cerr.flush();
        std::_Exit(0);
    }
    catch (const std::exception &e)
    {
        std::cerr << "[main] fatal exception: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "[main] fatal exception: unknown" << std::endl;
    }

    std::cout.flush();
    std::cerr.flush();
    std::_Exit(1);
}
