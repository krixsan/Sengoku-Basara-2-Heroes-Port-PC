#pragma once

#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace basara::dlss
{
    inline bool isDllPresent()
    {
        static int cached = -1;
        if (cached >= 0)
            return cached != 0;
#ifdef _WIN32
        HMODULE mod = LoadLibraryA("nvngx_dlss.dll");
        if (mod)
        {
            FreeLibrary(mod);
            cached = 1;
            return true;
        }
#endif
        cached = 0;
        return false;
    }

    inline const char *statusText()
    {
        return isDllPresent()
                   ? "NVIDIA DLSS DLL detected (SDK hook ready)"
                   : "DLSS DLL not present — using OpenGL FSR1 / CAS";
    }
} // namespace basara::dlss
