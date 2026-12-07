// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Physical host key mapping for the frontends

#pragma once
#include "emulator/emu_key.h"

namespace HostKeymap {
enum Platform { Windows, Mac, Xkb, Unknown };

inline int pc(unsigned int code)
{
    switch (code) {
    case 2: return '1';
    case 3: return '2';
    case 4: return '3';
    case 5: return '4';
    case 6: return '5';
    case 7: return '6';
    case 8: return '7';
    case 9: return '8';
    case 10: return '9';
    case 11: return '0';
    case 12: return '-';
    case 13: return '=';
    case 16: return 'Q';
    case 17: return 'W';
    case 18: return 'E';
    case 19: return 'R';
    case 20: return 'T';
    case 21: return 'Y';
    case 22: return 'U';
    case 23: return 'I';
    case 24: return 'O';
    case 25: return 'P';
    case 26: return '[';
    case 27: return ']';
    case 30: return 'A';
    case 31: return 'S';
    case 32: return 'D';
    case 33: return 'F';
    case 34: return 'G';
    case 35: return 'H';
    case 36: return 'J';
    case 37: return 'K';
    case 38: return 'L';
    case 39: return ';';
    case 40: return '\'';
    case 41: return '`';
    case 43: return '\\';
    case 44: return 'Z';
    case 45: return 'X';
    case 46: return 'C';
    case 47: return 'V';
    case 48: return 'B';
    case 49: return 'N';
    case 50: return 'M';
    case 51: return ',';
    case 52: return '.';
    case 53: return '/';
    case 57: return ' ';
    case 86: return '\\';
    default: return 0;
    }
}
inline int mac(unsigned int code)
{
    switch (code) {
    case 0: return 'A';
    case 1: return 'S';
    case 2: return 'D';
    case 3: return 'F';
    case 4: return 'H';
    case 5: return 'G';
    case 6: return 'Z';
    case 7: return 'X';
    case 8: return 'C';
    case 9: return 'V';
    case 10: return '\\';
    case 11: return 'B';
    case 12: return 'Q';
    case 13: return 'W';
    case 14: return 'E';
    case 15: return 'R';
    case 16: return 'Y';
    case 17: return 'T';
    case 18: return '1';
    case 19: return '2';
    case 20: return '3';
    case 21: return '4';
    case 22: return '6';
    case 23: return '5';
    case 24: return '=';
    case 25: return '9';
    case 26: return '7';
    case 27: return '-';
    case 28: return '8';
    case 29: return '0';
    case 30: return ']';
    case 31: return 'O';
    case 32: return 'U';
    case 33: return '[';
    case 34: return 'I';
    case 35: return 'P';
    case 37: return 'L';
    case 38: return 'J';
    case 39: return '\'';
    case 40: return 'K';
    case 41: return ';';
    case 42: return '\\';
    case 43: return ',';
    case 44: return '/';
    case 45: return 'N';
    case 46: return 'M';
    case 47: return '.';
    case 49: return ' ';
    case 50: return '`';
    default: return 0;
    }
}
inline int shifted(int key, bool shift)
{
    if (!shift) return key;
    const char base[] = "1234567890-=[]\\;',./`";
    const char upper[] = "!@#$%^&*()_+{}|:\"<>?~";
    for (unsigned int i = 0; base[i]; ++i)
        if (key == base[i]) return upper[i];
    return key;
}
inline int keypad(Platform platform, unsigned int code)
{
    if (platform == Mac) {
        switch (code) {
        case 82: return '0'; case 83: return '1'; case 84: return '2';
        case 85: return '3'; case 86: return '4'; case 87: return '5';
        case 88: return '6'; case 89: return '7'; case 91: return '8';
        case 92: return '9'; case 65: return '.'; case 95: return '.';
        case 67: return '*'; case 69: return '+'; case 78: return '-';
        case 75: return '/'; case 81: return '=';
        default: return 0;
        }
    }
    // Windows extended scan codes distinguish the dedicated navigation keys.
    // XKB's keypad digits keep their physical identity with Num Lock off too.
    switch (code) {
    case 82: return '0'; case 79: return '1'; case 80: return '2';
    case 81: return '3'; case 75: return '4'; case 76: return '5';
    case 77: return '6'; case 71: return '7'; case 72: return '8';
    case 73: return '9'; case 83: return '.';
    case 55: return '*'; case 74: return '-'; case 78: return '+';
    default: return 0;
    }
}
inline int translate(Platform platform, unsigned int scan, unsigned int vk, int key, int mods)
{
    if (platform == Unknown) return key;
    unsigned int code = platform == Mac ? vk : scan;
    if (platform == Xkb) {
        if (code < 8) return key;
        code -= 8;
    }
    if (platform == Windows && !scan) return key;
    // Leave Ctrl+Break and platform modifier semantics intact.
    if (key == EmuKey::Cancel) return key;
    if ((platform == Mac && code == 76)
        || (platform == Windows && (code == 0x11c || code == 0xe01c))
        || (platform == Xkb && code == 96)) return EmuKey::Enter;
    if ((platform == Windows && (code == 0x135 || code == 0xe035))
        || (platform == Xkb && code == 98)) return '/' | EmuKey::Keypad;
    const int kp = keypad(platform, code);
    if (kp) return kp | EmuKey::Keypad;
    const int base = platform == Mac ? mac(code) : pc(code);
    return base ? shifted(base, (mods & EmuKey::ShiftModifier) != 0) : key;
}
inline unsigned int identity(Platform platform, unsigned int scan, unsigned int vk)
{
    return platform == Mac ? vk + 1 : scan;
}
} // namespace HostKeymap
