// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Physical host key mapping regression checks

#include "host_keymap.h"
#include <cstdlib>
#include <iostream>

static int checks;
static void equal(int actual, int expected)
{
    ++checks;
    if (actual != expected) {
        std::cerr << "check " << checks << ": " << actual << " != " << expected << '\n';
        std::exit(1);
    }
}
int main()
{
    using namespace HostKeymap;
    // Independent fixtures: physical US rows and Apple's virtual key positions.
    const char* rows[] = {"1234567890-=", "QWERTYUIOP[]", "ASDFGHJKL;'`", "\\ZXCVBNM,./", " "};
    const char* shiftedRows[] = {"!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"~", "|ZXCVBNM<>?", " "};
    const unsigned int starts[] = {2,16,30,43,57};
    const unsigned int macRows[][12] = {
        {18,19,20,21,23,22,26,28,25,29,27,24},
        {12,13,14,15,17,16,32,34,31,35,33,30},
        {0,1,2,3,5,4,38,40,37,41,39,50},
        {42,6,7,8,9,11,45,46,43,47,44}, {49}
    };
    for (int row=0; row<5; ++row)
        for (unsigned int i=0; rows[row][i]; ++i)
            for (int shift=0; shift<2; ++shift)
                for (int language=0; language<3; ++language) {
                    const int reported = language == 0 ? rows[row][i] : (language == 1 ? 0x419 : 0x44d);
                    const int mods = shift ? EmuKey::ShiftModifier : 0;
                    const int expected = shift ? shiftedRows[row][i] : rows[row][i];
                    equal(translate(Windows,starts[row]+i,0,reported,mods),expected);
                    equal(translate(Xkb,starts[row]+i+8,0,reported,mods),expected);
                    equal(translate(Mac,0,macRows[row][i],reported,mods),expected);
                }
    equal(translate(Mac,0,0,0x424,0), 'A');
    equal(identity(Mac,0,0),1);
    equal(identity(Mac,0,19),20);
    equal(identity(Windows,30,0),30);
    equal(translate(Windows,86,0,'<',EmuKey::ShiftModifier),'|');
    equal(translate(Xkb,94,0,'<',0),'\\');
    equal(translate(Mac,0,10,'<',EmuKey::ShiftModifier),'|');
    const unsigned int pcDigits[] = {82,79,80,81,75,76,77,71,72,73};
    const unsigned int macDigits[] = {82,83,84,85,86,87,88,89,91,92};
    for (int i=0; i<10; ++i) {
        equal(translate(Windows,pcDigits[i],0,EmuKey::Home,0),('0'+i)|EmuKey::Keypad);
        equal(translate(Xkb,pcDigits[i]+8,0,EmuKey::Home,0),('0'+i)|EmuKey::Keypad);
        equal(translate(Mac,0,macDigits[i],0,0),('0'+i)|EmuKey::Keypad);
    }
    equal(translate(Mac,0,65,',',0),'.'|EmuKey::Keypad);
    equal(translate(Windows,0x135,0,'/',0),'/'|EmuKey::Keypad);
    equal(translate(Windows,0xe035,0,'/',0),'/'|EmuKey::Keypad);
    equal(translate(Xkb,106,0,'/',0),'/'|EmuKey::Keypad);
    equal(translate(Windows,0x11c,0,EmuKey::Return,0),EmuKey::Enter);
    equal(translate(Xkb,104,0,EmuKey::Return,0),EmuKey::Enter);
    equal(translate(Mac,0,76,EmuKey::Return,0),EmuKey::Enter);
    equal(translate(Windows,0x147,0,EmuKey::Home,0),EmuKey::Home);
    equal(translate(Xkb,110,0,EmuKey::Home,0),EmuKey::Home);
    equal(translate(Mac,0,123,EmuKey::Left,EmuKey::Keypad),EmuKey::Left);
    equal(translate(Windows,70,0,EmuKey::Cancel,0),EmuKey::Cancel);
    equal(translate(Unknown,30,0,0x419,0),0x419);
    equal(translate(Windows,0,0,'?',0),'?');
    equal(translate(Xkb,0,0,'?',0),'?');
    equal(translate(Mac,0,255,'?',0),'?');
    equal(translate(Windows,30,0,'A',EmuKey::AltModifier),'A');
    std::cout << checks << " host key checks passed\n";
}
