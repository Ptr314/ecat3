// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: AZBK controller of the БК (MAXIOL): memory mapper and board registers

#include <cstring>

#include "azbk.h"
#include "emulator/utils.h"
#include "dsk_tools/core.h"

// Absolute board register addresses
static const unsigned int R_130   = 0177130;
static const unsigned int R_WIN   = 0177300;    // 177300-177336
static const unsigned int R_WIN_E = 0177337;
static const unsigned int R_ACT   = 0177340;
static const unsigned int R_RO    = 0177342;
static const unsigned int R_SHDW  = 0177344;
static const unsigned int R_CTRL  = 0177346;
static const unsigned int R_C130  = 0177350;
static const unsigned int R_C716  = 0177352;
static const unsigned int R_VER   = 0177370;
static const unsigned int R_716   = 0177716;

const unsigned int AZBK::IO_PAGE;

// Read-only bits of 177346 identify board revision (0) and modification.
static const unsigned int CTRL_READ_ONLY = AZBK::CTRL_REV037 | 3u;

// Windows 8-11 when 177716 selects БК0011М ROM (MAXIOL Verilog §5.2.2).
// Bit 1 maps 327 at 100000 and 325 at 120000. Bit 0 maps 328 and 329.
static const unsigned int ROM9_PAGES[4] = { 0124, 0125, 0122, 0123 };
static const unsigned int ROM8_PAGES[4] = { 0126, 0127, 0130, 0131 };

AZBK::AZBK(InterfaceManager *im, EmulatorConfigDevice *cd):
    AddressableDevice(im, cd),
    i_bk_sys(this, im, 5, "bk_sys", MODE_R)
{
    addresable_size = 0200000;
    can_read = true;
    can_write = true;
}

emulator::Result AZBK::load_config(SystemData *sd)
{
    emulator::Result res = AddressableDevice::load_config(sd);
    if (!res) return res;

    const std::string bad = "{ComputerDevice|" + std::string(QT_TRANSLATE_NOOP("ComputerDevice", "Incorrect parameters for")) + "} " + name;

    m_ram = dynamic_cast<Memory*>(im->dm->get_device_by_name(cd->get_parameter("ram").value));
    // Require plain RAM through СМК page 0377 for direct controller access.
    if (m_ram == nullptr || !m_ram->is_plain() || m_ram->get_size() < (SMK_PAGE + SMK_PAGES) * PAGE_BYTES)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, bad);
    m_buf = m_ram->get_buffer();
    m_ram_size = m_ram->get_size();
    m_page_gen.assign(PAGES, 0);

    if (cd->get_parameter("machine").value != "bk11")
        return emulator::Result::error(emulator::ErrorCode::ConfigError, bad);

    const std::string mod = cd->get_parameter("modification", false).value;
    if (mod == "vp037") m_vp037 = true;
    else if (mod.empty() || mod == "none") m_vp037 = false;
    else return emulator::Result::error(emulator::ErrorCode::ConfigError, bad);

    m_fpga_version = read_confg_value(cd, "fpga_version", true, 0u) & 0177777;

    // ROM slots rom_NN use decimal R00..R63 numbering.
    m_slots.clear();
    for (const auto &p : cd->parameters) {
        if (p.name.compare(0, 4, "rom_") != 0) continue;
        unsigned int slot = 0;
        try {
            slot = (unsigned int)std::stoul(p.name.substr(4), nullptr, 10);
        } catch (std::exception &) {
            return emulator::Result::error(emulator::ErrorCode::ConfigError, bad + " (" + p.name + ")");
        }
        if (slot >= ROM_PAGES || str_trim(p.value).empty())
            return emulator::Result::error(emulator::ErrorCode::ConfigError, bad + " (" + p.name + ")");
        m_slots.push_back({slot, str_trim(p.value), 1});
    }
    m_logo = str_trim(cd->get_parameter("logo", false).value);

    // Check files now so missing files or overlapping slots cause
    // a configuration error instead of blank ROM after reset.
    std::vector<bool> used(ROM_PAGES, false);
    for (Slot &s : m_slots) {
        const std::string file = find_file_location(sd, s.file);
        const long long size = file.empty() ? -1 : dsk_tools::utf8_file_size(file);
        if (size <= 0)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{ROM|" + std::string(QT_TRANSLATE_NOOP("ROM", "File not found")) + "} " + s.file);
        const unsigned int pages = (unsigned int)((size + PAGE_BYTES - 1) / PAGE_BYTES);
        s.pages = pages;
        for (unsigned int i = 0; i < pages; i++) {
            if (s.slot + i >= ROM_PAGES || used[s.slot + i])
                return emulator::Result::error(emulator::ErrorCode::ConfigError, bad + " (rom_" + std::to_string(s.slot) + ")");
            used[s.slot + i] = true;
        }
    }

    m_mapper = dynamic_cast<MemoryMapper*>(im->dm->get_device_by_name("mapper", false));
    return emulator::Result::ok();
}

// While holding БК HALT low the microcontroller loads AZ.INI
// ROMs into pages 0100 and up. Pad short files with zeros.
void AZBK::load_slots()
{
    if (m_buf == nullptr) return;
    memset(m_buf + ROM_PAGE * PAGE_BYTES, 0, ROM_PAGES * PAGE_BYTES);
    for (const Slot &s : m_slots) {
        const std::string data = dsk_tools::utf8_read_file(find_file_location(sd, s.file));
        const size_t at = (ROM_PAGE + s.slot) * PAGE_BYTES;
        const size_t room = (ROM_PAGE + ROM_PAGES) * PAGE_BYTES - at;
        memcpy(m_buf + at, data.data(), std::min(data.size(), room));
    }
    if (!m_logo.empty()) {
        const std::string data = dsk_tools::utf8_read_file(find_file_location(sd, m_logo));
        const size_t room = (ROM_PAGE - LOGO_PAGE) * PAGE_BYTES;
        memcpy(m_buf + LOGO_PAGE * PAGE_BYTES, data.data(), std::min(data.size(), room));
    }
}

void AZBK::reset(bool cold)
{
    AddressableDevice::reset(cold);
    if (cold) {
        // All registers start at zero, including bits 6-8 of 177346
        // used by the boot ROM to detect its first pass and restart.
        memset(m_win, 0, sizeof(m_win));
        m_active = m_ro = m_shadow = 0;
        m_ctrl = 0;
        m_copy130 = m_copy716 = 0;
        memset(m_pre_smk_win, 0, sizeof(m_pre_smk_win));
        m_pre_smk_active = m_pre_smk_ro = 0;
        memset(m_pre_b11m_win, 0, sizeof(m_pre_b11m_win));
        m_pre_b11m_active = m_pre_b11m_shadow = false;
        m_last716 = 0;
    }
    // БК reset means low HALT to the controller.
    // Reload ROMs and restore the startup mapping.
    restart();
}

void AZBK::restart()
{
    load_slots();
    touch_all();
    halt1();
}

// STATE_HLT_HALT1 (MAXIOL Verilog §7.2). Only window 15
// with the boot ROM replies. Retain 177342 and 177344.
void AZBK::halt1()
{
    m_halts++;
    m_win[15] = ROM_PAGE;
    m_active = 0100000;
    m_ctrl &= ~(CTRL_WIN1OFF | CTRL_V100 | CTRL_014OFF | CTRL_037OFF);
    if (m_vp037) m_ctrl = (m_ctrl | CTRL_REV037) & ~CTRL_WIN1MOD;
    else m_ctrl &= ~CTRL_REV037;
    m_ctrl &= ~3u;
    m_smk_flag = false;
    m_start = true;
    routes_changed();
}

//---------------------------------------------------------------- Windows ---

bool AZBK::window_ro(unsigned int n) const
{
    const unsigned int page = m_win[n];
    return ((m_ro >> n) & 1) != 0 || (page >= ROM_PAGE && page < ROM_PAGE + ROM_PAGES);
}

// The 037 modification disables БК RAM at 000000-137777 via bit 9 of 177346
// when bit 14 is set. ROMs in the 100000 window bypass 037 and remain visible.
bool AZBK::bk_memory_off(unsigned int n) const
{
    if (n >= 12 || !m_vp037 || (m_ctrl & CTRL_037OFF) == 0) return false;
    if (n >= 8 && (i_bk_sys.value & 033) != 0) return false;
    return true;
}

bool AZBK::bk_ram_under(unsigned int n) const
{
    if (n >= 12) return false;
    if (n >= 8 && (i_bk_sys.value & 033) != 0) return false;
    return !bk_memory_off(n);
}

uint32_t AZBK::route_key(unsigned int n) const
{
    return ((m_active >> n) & 1)
         | (((m_shadow >> n) & 1) << 1)
         | ((window_ro(n) ? 1u : 0u) << 2)
         | ((bk_memory_off(n) ? 1u : 0u) << 3);
}

void AZBK::routes_changed()
{
    bool changed = false;
    for (unsigned int n = 0; n < 16; n++) {
        const uint32_t k = route_key(n);
        if (k != m_route_key[n]) { m_route_key[n] = k; changed = true; }
    }
    if (changed && m_mapper != nullptr) m_mapper->routing_changed();
}

// Underlying БК0011М windows 0-7 hold RAM, 8-11 RAM or ROM per 177716 bits 0-4
// (3 and 4 select absent external ROMs), 12-13 БОС ROM and 14-15 nothing.
unsigned int AZBK::route(unsigned int address, unsigned int mode)
{
    const unsigned int n = (address / PAGE_BYTES) & 15;
    const bool active = ((m_active >> n) & 1) != 0;
    const bool off = bk_memory_off(n);
    if (mode != MODE_W) {
        if (!active) return off ? ROUTE_TIMEOUT : ROUTE_PASS;
        bool bk_answers;
        if (n < 8) bk_answers = !off;
        else if (n < 12) bk_answers = (i_bk_sys.value & 3) != 0 || ((i_bk_sys.value & 030) == 0 && !off);
        else bk_answers = n < 14;
        // Both reply. OR their data on the bus.
        return bk_answers ? ROUTE_OR : ROUTE_ANSWER;
    }
    if (active) {
        // A read-only window passes writes to underlying memory if present
        // (gid behaviour, board reply still open in question Б.12).
        if (window_ro(n)) return off ? ROUTE_TIMEOUT : ROUTE_PASS;
        return bk_ram_under(n) ? ROUTE_THROUGH : ROUTE_ANSWER;
    }
    // Shadow writes copy БК memory data into the window page without asserting RPLY.
    if (((m_shadow >> n) & 1) != 0 && !window_ro(n)) return ROUTE_SNOOP;
    return off ? ROUTE_TIMEOUT : ROUTE_PASS;
}

//------------------------------------------------------- 177716 and 177130 ---

// Accept 177716 writes with bit 11 set on БК0011М
// or БК0010 with 037 memory replacement. Remap windows
// 0-11 from БК11М page numbers (MAXIOL Verilog §5.2).
void AZBK::write_716(unsigned int w)
{
    w &= 0177777;
    if ((w & 04000) == 0) return;
    const bool bk10 = (m_ctrl & CTRL_BK10) != 0;
    if (bk10 && !((m_ctrl & CTRL_037OFF) && (m_ctrl & CTRL_REV037))) return;
    m_copy716 = w;

    const unsigned int win0 = (w >> 12) & 7;
    const unsigned int win1 = (w >> 8) & 7;
    const bool roms01 = (w & 3) != 0;
    const bool roms34 = (w & 030) != 0;
    const bool c9 = (m_ctrl & CTRL_037OFF) != 0;

    for (unsigned int i = 0; i < 4; i++)
        m_pre_b11m_win[i] = (w & 2) ? ROM9_PAGES[i] : (w & 1) ? ROM8_PAGES[i] : (win1 << 2) + i;
    m_pre_b11m_active = roms01 ? (m_ctrl & CTRL_ROM11) != 0 : roms34 ? false : c9;
    m_pre_b11m_shadow = (roms01 || roms34) ? false : !c9;

    // The initial block 000000-037777 always uses БК page 0.
    for (unsigned int i = 0; i < 4; i++) {
        m_win[i] = 030 + i;
        m_win[4 + i] = (win0 << 2) + i;
    }
    m_active = (m_active & ~0377u) | (c9 ? 0377u : 0u);
    m_ro &= ~0377u;
    m_shadow = (m_shadow & ~0377u) | (c9 ? 0u : 0377u);

    if ((m_ctrl & CTRL_WIN1OFF) == 0) {
        for (unsigned int i = 0; i < 4; i++) m_win[8 + i] = m_pre_b11m_win[i];
        m_active = (m_active & ~07400u) | (m_pre_b11m_active ? 07400u : 0u);
        m_ro &= ~07400u;
        m_shadow = (m_shadow & ~07400u) | (m_pre_b11m_shadow ? 07400u : 0u);
    } else {
        // Window 1 belongs to СМК emulation.
        for (unsigned int i = 0; i < 4; i++) m_win[8 + i] = m_pre_smk_win[i];
        m_active = (m_active & ~07400u) | ((m_pre_smk_active & 017) << 8);
        m_ro = (m_ro & ~07400u) | ((m_pre_smk_ro & 017) << 8);
        m_shadow &= ~07400u;
    }
    routes_changed();
}

// At 177130 writing exactly 6 arms the next write. Bits 6-4 select mode
// and {10,3,2,0} select a page group in 0200-0377 (MAXIOL Verilog §6).
void AZBK::write_130(unsigned int w)
{
    w &= 0177777;
    if (!m_smk_flag) {
        m_smk_flag = (w == 6);
        return;
    }
    m_smk_flag = false;
    m_copy130 = w;

    const unsigned int page = ((w >> 10) & 1) << 3 | ((w >> 3) & 1) << 2 | ((w >> 2) & 1) << 1 | (w & 1);
    const unsigned int base = SMK_PAGE | (page << 3);
    unsigned int *p = m_pre_smk_win;
    // Keep previous settings for windows omitted by this mode.
    switch ((w >> 4) & 7) {
    case 7:     // Start selects boot ROM, КНГМД ROM and page.
        p[7] = 0100; p[6] = 0110; p[5] = base + 1; p[4] = base; p[3] = base + 7; p[2] = base + 6;
        m_pre_smk_active = 0374; m_pre_smk_ro = 0;
        break;
    case 3:     // Std10
        p[7] = base + 7; p[6] = 0110; p[5] = base + 5; p[4] = base + 4; p[3] = base + 3; p[2] = base + 2;
        m_pre_smk_active = 0374; m_pre_smk_ro = 0;
        break;
    case 5:     // ОЗУ10
        for (unsigned int i = 0; i < 8; i++) p[i] = base + i;
        m_pre_smk_active = 0377; m_pre_smk_ro = 0;
        break;
    case 1:     // All
        p[7] = base + 3; p[6] = base + 2; p[5] = base + 1; p[4] = base;
        p[3] = base + 7; p[2] = base + 6; p[1] = base + 5; p[0] = base + 4;
        m_pre_smk_active = 0377; m_pre_smk_ro = 0;
        break;
    case 6:     // Std11 selects standard БК11М ROM.
        p[7] = base + 7; p[6] = 0110; p[5] = 0121; p[4] = 0120;
        m_pre_smk_active = 0360; m_pre_smk_ro = 0;
        break;
    case 2:     // ОЗУ11
        for (unsigned int i = 4; i < 8; i++) p[i] = base + i;
        m_pre_smk_active = 0360; m_pre_smk_ro = 0;
        break;
    case 4:     // HLT10 makes window 100000 read-only.
        for (unsigned int i = 0; i < 8; i++) p[i] = base + i;
        m_pre_smk_active = 0377; m_pre_smk_ro = 1;
        break;
    default:    // 0, HLT11
        for (unsigned int i = 4; i < 8; i++) p[i] = base + i;
        m_pre_smk_active = 0360; m_pre_smk_ro = 0;
        break;
    }

    for (unsigned int i = 0; i < 4; i++) m_win[12 + i] = p[4 + i];
    m_active = (m_active & ~0170000u) | ((m_pre_smk_active & 0360) << 8);
    m_ro = (m_ro & ~0170000u) | ((m_pre_smk_ro & 0360) << 8);
    m_shadow &= ~0170000u;          // All СМК memory comes from AZ.

    if (w & 020) {
        for (unsigned int i = 0; i < 4; i++) m_win[8 + i] = p[i];
        m_active = (m_active & ~07400u) | ((m_pre_smk_active & 017) << 8);
        m_ro = (m_ro & ~07400u) | ((m_pre_smk_ro & 017) << 8);
        m_shadow &= ~07400u;
        m_ctrl |= CTRL_WIN1OFF;
    } else {
        for (unsigned int i = 0; i < 4; i++) m_win[8 + i] = m_pre_b11m_win[i];
        m_active = (m_active & ~07400u) | (m_pre_b11m_active ? 07400u : 0u);
        m_ro &= ~07400u;
        m_shadow = (m_shadow & ~07400u) | (m_pre_b11m_shadow ? 07400u : 0u);
        m_ctrl &= ~CTRL_WIN1OFF;
    }
    routes_changed();
}

//-------------------------------------------------------------- Registers ---

unsigned int AZBK::read_register(unsigned int address, bool direct)
{
    const unsigned int a = address & ~1u;
    unsigned int v = 0;
    if (a >= R_WIN && a <= R_WIN_E) v = m_win[(a - R_WIN) >> 1];
    else if (a == R_ACT)  v = m_active;
    else if (a == R_RO)   v = m_ro;
    else if (a == R_SHDW) v = m_shadow;
    else if (a == R_CTRL) v = m_ctrl;
    else if (a == R_C130) v = m_copy130;
    else if (a == R_C716) v = m_copy716;
    else if (a == R_VER)  v = m_fpga_version;
    else if (a == R_716) {
        // MAXIOL Verilog §5.1. Bits 15 and 7 read high. Bits 14-12 give the high
        // address with bit 15, 170000 at startup or 140000 for БК11М emulation
        // with 037 disabled. Key bit 6 requires PS/2 replacing 014, absent here.
        v = 0100200;
        if (m_start) v |= 070000;
        else if ((m_ctrl & CTRL_REV037) && (m_ctrl & CTRL_037OFF) && (m_ctrl & CTRL_BK11EMU)) v |= 040000;
        if (!direct) m_start = false;
    } else
        return _FFFF;
    return v & 0177777;
}

void AZBK::write_register(unsigned int address, unsigned int value)
{
    const unsigned int a = address & ~1u;
    value &= 0177777;
    if (a >= R_WIN && a <= R_WIN_E) {
        m_win[(a - R_WIN) >> 1] = value & 017777;
    } else if (a == R_ACT) {
        m_active = value;
    } else if (a == R_RO) {
        m_ro = value;
    } else if (a == R_SHDW) {
        m_shadow = value;
    } else if (a == R_CTRL) {
        m_ctrl = (value & ~CTRL_READ_ONLY) | (m_ctrl & CTRL_READ_ONLY);
    } else if (a == R_716) {
        m_last716 = value;
        write_716(value);
        return;
    } else if (a == R_130) {
        write_130(value);
        return;
    } else {
        return;     // 177350, 177352 and 177370 are read-only.
    }
    routes_changed();
}

// Merge a byte write with the existing register word.
static unsigned int merge_byte(unsigned int old, unsigned int address, unsigned int value)
{
    value &= 0xFF;
    return (address & 1) ? ((old & 0xFF) | (value << 8)) : ((old & 0xFF00) | value);
}

//-------------------------------------------------------------- Bus access ---

unsigned int AZBK::get_value(unsigned int address)
{
    if (address < IO_PAGE) {
        const unsigned int a = BKMemory::address(m_win[address / PAGE_BYTES], address);
        return (a < m_ram_size) ? m_buf[a] : 0xFF;
    }
    const unsigned int v = read_register(address, false);
    if (v == _FFFF) return v;
    return (address & 1) ? (v >> 8) : (v & 0xFF);
}

unsigned int AZBK::get_direct(unsigned int address)
{
    if (address < IO_PAGE) return get_value(address);
    const unsigned int v = read_register(address, true);
    if (v == _FFFF) return v;
    return (address & 1) ? (v >> 8) : (v & 0xFF);
}

unsigned int AZBK::get_value_word(unsigned int address)
{
    if (address < IO_PAGE) {
        const unsigned int a = BKMemory::address(m_win[address / PAGE_BYTES], address & ~1u);
        return (a + 1 < m_ram_size) ? (m_buf[a] | (m_buf[a + 1] << 8)) : 0177777;
    }
    return read_register(address, false);
}

void AZBK::set_value(unsigned int address, unsigned int value, bool force)
{
    (void)force;
    if (address < IO_PAGE) {
        const unsigned int n = address / PAGE_BYTES;
        if (window_ro(n)) return;
        write_ram(BKMemory::address(m_win[n], address), value);
        return;
    }
    const unsigned int a = address & ~1u;
    unsigned int old;
    if (a == R_716) old = m_last716;
    else if (a == R_130) old = 0;
    else {
        old = read_register(address, true);
        if (old == _FFFF) return;
    }
    write_register(address, merge_byte(old, address, value));
}

void AZBK::set_value_word(unsigned int address, unsigned int value, bool force)
{
    (void)force;
    if (address < IO_PAGE) {
        const unsigned int n = address / PAGE_BYTES;
        if (window_ro(n)) return;
        const unsigned int a = BKMemory::address(m_win[n], address & ~1u);
        if (a + 1 < m_ram_size) {
            m_buf[a] = (uint8_t)value;
            m_buf[a + 1] = (uint8_t)(value >> 8);
            touch_page(m_win[n]);
        }
        return;
    }
    write_register(address, value);
}

void AZBK::write_ram(unsigned int address, unsigned int value)
{
    if (address >= m_ram_size) return;
    m_buf[address] = (uint8_t)value;
    touch_page(address / PAGE_BYTES);
}

// The register area is read-only in a CPU dump.
bool AZBK::debug_writable(unsigned int address) const
{
    return address < IO_PAGE && !window_ro(address / PAGE_BYTES);
}

//---------------------------------------------------------------- Snapshot ---

void AZBK::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.array("windows", m_win, 16);
    w.u("active", m_active, 16);
    w.u("readonly", m_ro, 16);
    w.u("shadow", m_shadow, 16);
    w.u("control", m_ctrl, 16);
    w.u("copy130", m_copy130, 16);
    w.u("copy716", m_copy716, 16);
    w.u("last716", m_last716, 16);
    w.b("start", m_start);
    w.b("smk_flag", m_smk_flag);
    w.array("smk_windows", m_pre_smk_win, 8);
    w.u("smk_active", m_pre_smk_active, 8);
    w.u("smk_readonly", m_pre_smk_ro, 8);
    w.array("b11m_windows", m_pre_b11m_win, 4);
    w.b("b11m_active", m_pre_b11m_active);
    w.b("b11m_shadow", m_pre_b11m_shadow);
}

emulator::Result AZBK::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;
    r.array("windows", m_win, 16);
    for (unsigned int &v : m_win) v &= 017777;
    r.u("active", m_active);
    r.u("readonly", m_ro);
    r.u("shadow", m_shadow);
    r.u("control", m_ctrl);
    r.u("copy130", m_copy130);
    r.u("copy716", m_copy716);
    r.u("last716", m_last716);
    r.b("start", m_start);
    r.b("smk_flag", m_smk_flag);
    r.array("smk_windows", m_pre_smk_win, 8);
    r.u("smk_active", m_pre_smk_active);
    r.u("smk_readonly", m_pre_smk_ro);
    r.array("b11m_windows", m_pre_b11m_win, 4);
    r.b("b11m_active", m_pre_b11m_active);
    r.b("b11m_shadow", m_pre_b11m_shadow);
    // route() replies changed. Invalidate the
    // mapper cache and redraw the entire display.
    touch_all();
    for (uint32_t &k : m_route_key) k = ~0u;
    routes_changed();
    return emulator::Result::ok();
}

//------------------------------------------------------------------ Fields ---

std::vector<DeviceFieldInfo> AZBK::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"windows",  "Each 4 KB window: the AZ page and A (answers), R (read only), S (shadow)", false});
    r.push_back({"pages",    "AZ page of the windows 0-15 (0177300-0177336)",          false});
    r.push_back({"active",   "0177340: windows that answer",                            false});
    r.push_back({"readonly", "0177342: read-only windows",                              false});
    r.push_back({"shadow",   "0177344: shadow windows",                                 false});
    r.push_back({"control",  "0177346: mapper control",                                 false});
    r.push_back({"start",    "1 until the processor's start read of 0177716 (start at 0170000)", false});
    r.push_back({"last_716", "0177352: last memory write to 0177716 taken by the mapper", false});
    r.push_back({"last_130", "0177350: last mode written to 0177130 (СМК)",              false});
    r.push_back({"smk_flag", "1 after 6 was written to 0177130",                        false});
    return r;
}

bool AZBK::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    auto number = [&out](unsigned int v, unsigned int width) {
        out.numeric = true;
        out.width = width;
        out.values.push_back(v);
        return true;
    };
    if (field == "pages") {
        out.numeric = true;
        out.width = 16;
        for (unsigned int n = 0; n < 16; n++) out.values.push_back(m_win[n]);
        return true;
    }
    if (field == "active")   return number(m_active, 16);
    if (field == "readonly") return number(m_ro, 16);
    if (field == "shadow")   return number(m_shadow, 16);
    if (field == "control")  return number(m_ctrl, 16);
    if (field == "start")    return number(m_start ? 1 : 0, 1);
    if (field == "last_716") return number(m_copy716, 16);
    if (field == "last_130") return number(m_copy130, 16);
    if (field == "smk_flag") return number(m_smk_flag ? 1 : 0, 1);
    if (field == "windows") {
        out.numeric = false;
        for (unsigned int n = 0; n < 16; n++) {
            std::string flags;
            flags += ((m_active >> n) & 1) ? 'A' : '-';
            flags += window_ro(n) ? 'R' : '-';
            flags += ((m_shadow >> n) & 1) ? 'S' : '-';
            if (!out.text.empty()) out.text += "\n";
            out.text += "        " + oct_str(n << 12, 6) + ": " + oct_str(m_win[n], 5) + " " + flags;
        }
        return true;
    }
    return AddressableDevice::get_field(field, from, to, out);
}

ComputerDevice * create_azbk(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new AZBK(im, cd);
}
