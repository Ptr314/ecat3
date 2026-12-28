// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ZX Spectrum keyboard overlay on the machine keyboard

#include "emulator/utils.h"
#include "emulator/devices/common/keyboard.h"
#include "zx_keyboard.h"

ZXKeyboard::ZXKeyboard(InterfaceManager *im, EmulatorConfigDevice *cd):
    AddressableDevice(im, cd)
    , i_port(this, im, 16, "port", MODE_R)
    , i_ear(this, im, 1, "ear", MODE_R)
    , i_control(this, im, 8, "control", MODE_W)
{
    //Poll periodically. Toggling on port reads would
    //switch scanning repeatedly while Ф10 is held.
    m_clocked = true;
    addresable_size = 1;
    can_write = false;
    set_default_matrix();
}

// ZX Spectrum matrix. Address bit A8+N selects a half-row
// and result bits 0-4 follow the key order below.
//
// The machine manual overlays the 40 Spectrum keys by
// position on Арго with Cyrillic labels. QWERTYUIOP maps
// to ЙЦУКЕНГШЩЗ, ASDFGHJKL to ФЫВАПРОЛД and ZXCVBNM to ЯЧСМИТЬ.
// The Арго ROM assigns Latin codes to these same keys.
//
// Three special positions matter. CAPS SHIFT
// uses ДОП instead of the Арго matrix Shift.
// SYMBOL SHIFT uses Б (comma on Арго) and SPACE
// (BREAK) uses Ю (period). The last two occupy
// the Spectrum SYMBOL SHIFT and space positions
// on the bottom row. The ordinary Арго space
// bar and Shift have no effect in ZX mode.
void ZXKeyboard::set_default_matrix()
{
    static const char * m[8][5] = {
        {"key_dop",     "key_z",     "key_x",     "key_c",     "key_v"},
        {"key_a",       "key_s",     "key_d",     "key_f",     "key_g"},
        {"key_q",       "key_w",     "key_e",     "key_r",     "key_t"},
        {"key_1",       "key_2",     "key_3",     "key_4",     "key_5"},
        {"key_0",       "key_9",     "key_8",     "key_7",     "key_6"},
        {"key_p",       "key_o",     "key_i",     "key_u",     "key_y"},
        {"key_enter",   "key_l",     "key_k",     "key_j",     "key_h"},
        {"key_dot",     "key_comma", "key_m",     "key_n",     "key_b"}
    };
    for (unsigned int r = 0; r < 8; r++)
        for (unsigned int b = 0; b < 5; b++)
            m_matrix[r][b] = m[r][b];
}

emulator::Result ZXKeyboard::load_config(SystemData *sd)
{
    emulator::Result res = AddressableDevice::load_config(sd);
    if (!res) return res;

    const std::string name_kbd = read_confg_value(cd, "keyboard", false, std::string("keyboard"));
    Source = dynamic_cast<Keyboard*>(im->dm->get_device_by_name(name_kbd));
    if (Source == nullptr)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{ZXKeyboard|" + std::string(QT_TRANSLATE_NOOP("ZXKeyboard", "A keyboard device is expected")) + "} " + name);

    return emulator::Result::ok();
}

// A zero selects a half-row in the address and indicates
// a pressed key in the result. AND all selected rows.
unsigned int ZXKeyboard::get_value(MAYBE_UNUSED unsigned int address)
{
    const unsigned int sel = (i_port.value >> 8) & 0xFF;
    unsigned int res = 0x1F;

    //With scanning disabled the Spectrum sees no keys.
    //The independent tape input remains active.
    if (!m_scan)
    {
        m_last = res | 0xA0 | (ear_level()?0x40:0);
        return m_last;
    }

    //Polling has prepared the matrix. Only AND the selected
    //rows here because the ROM reads this port continuously.
    for (unsigned int r = 0; r < 8; r++)
        if (((sel >> r) & 1) == 0) res &= m_rows[r];

    //Unconnected bits 5 and 7 read high. Tape
    //input bit 6 also reads high if disconnected
    //or undriven, preserving behaviour without tape.
    m_last = res | 0xA0 | (ear_level()?0x40:0);
    return m_last;
}

// An unwired or undriven tape line reads
// high (_FFFF for a silent mounted tape).
bool ZXKeyboard::ear_level() const
{
    if (i_ear.linked == 0 || i_ear.value == _FFFF) return true;
    return (i_ear.value & 1) != 0;
}

unsigned int ZXKeyboard::get_direct(unsigned int address)
{
    return get_value(address);
}

void ZXKeyboard::set_value(MAYBE_UNUSED unsigned int address, MAYBE_UNUSED unsigned int value, MAYBE_UNUSED bool force)
{
    //Spectrum writes here control border colour and
    //speaker. Арго routes writes to $FE through zx-port
    //for individual bit wiring. Ignore them here.
}

std::vector<DeviceFieldInfo> ZXKeyboard::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"rows", "All eight half-rows as the machine would read them", false});
    r.push_back({"ear",  "Tape input, bit 6 of the port: 1 when nothing drives it", false});
    r.push_back({"scan", "1 while key scanning is on, F10 toggles it",                 false});
    return r;
}

bool ZXKeyboard::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    if (field == "scan")
    {
        out.numeric = true; out.width = 8;
        out.values.push_back(m_scan?1:0);
        return true;
    }
    if (field == "ear")
    {
        out.numeric = true; out.width = 8;
        out.values.push_back(ear_level()?1:0);
        return true;
    }
    if (field == "rows")
    {
        out.numeric = true; out.width = 8;
        //Guest readback shows no keys with scanning off.
        if (!m_scan)
        {
            for (unsigned int r = 0; r < 8; r++) out.values.push_back(0xFF);
            return true;
        }
        for (unsigned int r = 0; r < 8; r++) out.values.push_back(m_rows[r] | 0xE0u);
        return true;
    }
    return AddressableDevice::get_field(field, from, to, out);
}

void ZXKeyboard::reset(MAYBE_UNUSED bool cold)
{
    //After reset the keyboard stays inactive until Ф10.
    m_scan = false;
    m_f10_down = false;
    m_ticks = 0;
    m_control = 0;
    for (unsigned int r = 0; r < 8; r++) m_rows[r] = 0x1F;
}

// Save scanning enable and tape command
// as board latches so a ZX snapshot with
// scanning enabled resumes that way. Omit
// the matrix because host keys are released
// on restore. The first poll rebuilds it.
void ZXKeyboard::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.b("scan", m_scan);
    w.u("control", m_control, 8);
}

emulator::Result ZXKeyboard::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;
    r.b("scan", m_scan);
    r.u("control", m_control);
    m_f10_down = false;
    return emulator::Result::ok();
}

// Pass command bits through in the tape transport's own encoding.
#define ZXK_PLAY     0x10
#define ZXK_BACK     0x20
#define ZXK_FORWARD  0x40
#define ZXK_STOP     0x80

void ZXKeyboard::clock(unsigned int counter)
{
    //Poll every millisecond to catch key edges.
    //ids_held() copies a vector under lock
    //and is too costly per instruction.
    m_ticks += counter;
    const unsigned int step = (m_system_clock > 0)?(m_system_clock / 1000):1000;
    if (m_ticks < step) return;
    m_ticks -= step;
    sample_keys();
}

// Hardware handles Ф10 and arrows independently
// of the CPU, so tape controls work during a game.
void ZXKeyboard::sample_keys()
{
    if (Source == nullptr) return;
    const std::vector<std::string> held = Source->ids_held();

    for (unsigned int r = 0; r < 8; r++)
    {
        unsigned int v = 0x1F;
        for (unsigned int b = 0; b < 5; b++)
        {
            const std::string & id = m_matrix[r][b];
            if (id.empty()) continue;
            for (size_t i = 0; i < held.size(); i++)
                if (held[i] == id) { v &= ~(1u << b); break; }
        }
        m_rows[r] = (uint8_t)v;
    }

    bool f10 = false, up = false, down = false, left = false, right = false;
    for (size_t i = 0; i < held.size(); i++)
    {
        const std::string & k = held[i];
        if      (k == "key_f10")   f10 = true;
        else if (k == "key_up")    up = true;
        else if (k == "key_down")  down = true;
        else if (k == "key_left")  left = true;
        else if (k == "key_right") right = true;
    }

    //Toggle scanning on the Ф10 press edge only.
    if (f10 && !m_f10_down) m_scan = !m_scan;
    m_f10_down = f10;

    //Arrows require scanning too. Without
    //polling the hardware cannot see them.
    if (!m_scan) return;

    //Latch the command until another arrow, like a transport
    //button. Releasing a key must not stop the tape.
    unsigned int c = m_control;
    if (up)         c = ZXK_PLAY;
    else if (down)  c = ZXK_STOP;
    else if (left)  c = ZXK_BACK;
    else if (right) c = ZXK_FORWARD;
    if (c != m_control)
    {
        m_control = c;
        i_control.change(c);
    }
}

ComputerDevice * create_zx_keyboard(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new ZXKeyboard(im, cd);
}
