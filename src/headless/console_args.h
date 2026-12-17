// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Read UTF-8 arguments for the console programs

#pragma once

#include <string>
#include <vector>

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
    #include <shellapi.h>
#endif

//The arguments in UTF-8, which is what the core takes a file name in. On
//Windows argv is in the code page of the system, where "БК0010" of --platform
//or a program in a Cyrillic folder does not survive; the wide command line is
//converted instead
inline std::vector<std::string> utf8_arguments(int argc, char *argv[])
{
    std::vector<std::string> out;
#ifdef _WIN32
    int n = 0;
    LPWSTR * w = CommandLineToArgvW(GetCommandLineW(), &n);
    if (w != nullptr)
    {
        for (int i = 0; i < n; i++)
        {
            const int size = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, nullptr, 0, nullptr, nullptr);
            std::string s(size > 0 ? size - 1 : 0, '\0');
            if (size > 1) WideCharToMultiByte(CP_UTF8, 0, w[i], -1, &s[0], size, nullptr, nullptr);
            out.push_back(s);
        }
        LocalFree(w);
        return out;
    }
#endif
    for (int i = 0; i < argc; i++) out.push_back(argv[i]);
    return out;
}
