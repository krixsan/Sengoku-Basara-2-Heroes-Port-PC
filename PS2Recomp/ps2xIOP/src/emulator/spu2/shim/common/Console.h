// ps2recomp: minimal standalone Console.h for SPU2 (no DEV9 dependency).
#pragma once

#include "common/Pcsx2Defs.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>

struct Ps2xConsoleWriter
{
    int level;

    void WriteLn(const char *fmt, ...) const
    {
        static const bool s_log = std::getenv("PS2X_SPU2_LOG") != nullptr;
        if (!s_log)
            return;
        va_list args;
        va_start(args, fmt);
        std::vfprintf(stderr, fmt, args);
        std::fputc('\n', stderr);
        va_end(args);
    }

    void Warning(const char *fmt, ...) const
    {
        static const bool s_log = std::getenv("PS2X_SPU2_LOG") != nullptr;
        if (!s_log)
            return;
        std::fputs("[spu2] warning: ", stderr);
        va_list args;
        va_start(args, fmt);
        std::vfprintf(stderr, fmt, args);
        std::fputc('\n', stderr);
        va_end(args);
    }

    void Error(const char *fmt, ...) const
    {
        std::fputs("[spu2] error: ", stderr);
        va_list args;
        va_start(args, fmt);
        std::vfprintf(stderr, fmt, args);
        std::fputc('\n', stderr);
        va_end(args);
    }
};

inline constexpr Ps2xConsoleWriter Console{1};
inline constexpr Ps2xConsoleWriter DevCon{2};
