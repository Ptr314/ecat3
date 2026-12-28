// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: AZBK controller of the БК (MAXIOL): memory mapper and board registers, header

#pragma once

#include <string>
#include <vector>

#include "emulator/core.h"
#include "bk_memory.h"

// MAXIOL AZBK on the БК0011М МПИ bus. This device handles the 32 MiB
// mapper, board registers and startup. Separate devices handle video
// and blitting (azbk-vga), sound (azbk-sound) and AZ disks (azbk-disk).
//
// Based on MAXIOL's «Модель управления памятью в AZ V2»
// (forum.maxiol.com thread 5556, 2023-04-13 revision with FPGA
// Verilog excerpts) and AZBOOT sources (docs-external/BK/AZBK).
//
// AZ memory has 8192 4 KiB pages (13-bit indices). Pages 0-037
// shadow БК11М (page c maps to 4c..4c+3), 040-077 hold service data
// (logo at 040), 0100-0177 are ROM slots R00..R63 writable only
// by the controller, 0200-0377 emulate СМК-512 and the rest are free.
// БК has 16 separate 4 KiB windows ending at 176777 in window 15.
// Register 177300+2n selects the page for window n. Mask 177340
// enables replies (RPLY), 177342 selects read-only and 177344 shadows
// БК writes without replying. Reply takes precedence over shadow.
//
// One routed = 1 mapper range covers 000000-176777.
// Per window route() can answer alone, share the bus with
// БК memory (OR reads and broadcast writes), defer to БК,
// snoop writes (ROUTE_SNOOP leaves reply and timing to БК),
// or leave the bus unanswered when the 037 modification
// disables БК memory. Registers have separate mappings
// (azbk[177300] etc.). Observe writes to 177716 and 177130
// alongside the БК board and combine 177716 reads via or_read.
//
// Parameters
// ram           32 MiB AZ RAM (state_pages = 1)
// machine       bk11 selects underlying БК0011М memory
// modification  none for standard БК (windows 0-7 shadow only)
//               vp037 enables 037 control (177346 bit 14 set,
//               bit 9 disables БК memory at 000000-137777)
// fpga_version  FPGA firmware version read at 177370
// rom_NN        file for slot NN (decimal R00..R63 in MAXIOL AZ.INI)
//               starting at page 0100+NN. Larger files occupy
//               successive 4 KiB slots.
// logo          logo file at page 040
// ~bk_sys       БК system bits 0-4 (port-sys.alt[0-4]) selecting
//               host memory at 100000-137777
class AZBK: public AddressableDevice
{
public:
    // Avoid PAGE_SIZE, a limits.h macro in Emscripten and other C libraries.
    static const unsigned int PAGE_BYTES = BKMemory::SEGMENT_BYTES;
    static const unsigned int PAGES = 8192;             // 32 MB
    static const unsigned int ROM_PAGE = 0100;          // slot R00
    static const unsigned int ROM_PAGES = 0100;         // R00..R63
    static const unsigned int LOGO_PAGE = 040;
    static const unsigned int IO_PAGE = 0177000;
    static const unsigned int SMK_PAGE = 0200;
    static const unsigned int SMK_PAGES = 0200;

    // 177346 bits
    static const unsigned int CTRL_50HZ    = 1u << 2;
    static const unsigned int CTRL_V100    = 1u << 3;
    static const unsigned int CTRL_ROM11   = 1u << 5;
    static const unsigned int CTRL_CPU     = 7u << 6;
    static const unsigned int CTRL_037OFF  = 1u << 9;
    static const unsigned int CTRL_014OFF  = 1u << 10;
    static const unsigned int CTRL_BK11EMU = 1u << 11;
    static const unsigned int CTRL_BK10    = 1u << 12;
    static const unsigned int CTRL_WIN1MOD = 1u << 13;
    static const unsigned int CTRL_REV037  = 1u << 14;
    static const unsigned int CTRL_WIN1OFF = 1u << 15;

    // ROM slot R00..R63, file and number of slots occupied
    struct Slot { unsigned int slot; std::string file; unsigned int pages; };

private:
    Memory * m_ram = nullptr;
    uint8_t * m_buf = nullptr;          // Plain azbk-ram buffer avoids per-byte calls on bus and video paths.
    unsigned int m_ram_size = 0;
    MemoryMapper * m_mapper = nullptr;

    Interface i_bk_sys;                 // БК system register bits 0-4

    bool m_vp037 = false;               // 037 control modification
    unsigned int m_fpga_version = 0;

    // Mapper registers
    unsigned int m_win[16]{};           // 177300-177336, 13 bits
    unsigned int m_active = 0;          // 177340
    unsigned int m_ro = 0;              // 177342
    unsigned int m_shadow = 0;          // 177344
    unsigned int m_ctrl = 0;            // 177346
    unsigned int m_copy130 = 0;         // 177350
    unsigned int m_copy716 = 0;         // 177352 (reg_az_716)
    bool m_start = false;               // answer 170000 on startup read of 177716

    // СМК emulation at 177130. Writing 6 arms the latch. Preserve
    // preliminary settings for windows 8-15 omitted by a mode.
    bool m_smk_flag = false;
    unsigned int m_pre_smk_win[8]{};
    unsigned int m_pre_smk_active = 0;  // bits 0-7 represent windows 8-15
    unsigned int m_pre_smk_ro = 0;

    // Equivalent 177716 settings for 100000-137777, also
    // used when 177130 returns this window to БК11М.
    unsigned int m_pre_b11m_win[4]{};
    bool m_pre_b11m_active = false;
    bool m_pre_b11m_shadow = false;

    unsigned int m_last716 = 0;         // last 177716 word for byte writes

    // Page write counters let the display
    // skip lines whose pages have not changed.
    std::vector<uint32_t> m_page_gen;
    unsigned int m_halts = 0;           // low HALT on power-up, reset or command 037

    // ROM slots and logo files with load results
    std::vector<Slot> m_slots;
    std::string m_logo;

    // Window classes determine route() replies. Invalidate
    // mapper pages when classes change. BIOS rewrites the
    // windows on each TRAP, usually without changing class.
    uint32_t m_route_key[16]{};

    bool window_ro(unsigned int n) const;
    bool bk_memory_off(unsigned int n) const;     // 037 modification disabled БК memory
    bool bk_ram_under(unsigned int n) const;      // underlying БК RAM enabled
    uint32_t route_key(unsigned int n) const;
    void routes_changed();

    void write_716(unsigned int value);
    void write_130(unsigned int value);
    void apply_smk_high();
    void halt1();

    unsigned int read_register(unsigned int address, bool direct);
    void write_register(unsigned int address, unsigned int value);
    void load_slots();

public:
    AZBK(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;

    // Disk controller command 037 resets AZBK and БК as after
    // low HALT, including microcontroller reload of ROM slots.
    void restart();

    unsigned int route(unsigned int address, unsigned int mode) override;
    unsigned int get_value(unsigned int address) override;
    unsigned int get_direct(unsigned int address) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;
    bool debug_writable(unsigned int address) const override;

    // Shared AZ memory and board registers for display, blitter, sound and disk
    uint8_t * memory() const { return m_buf; }
    unsigned int memory_size() const { return m_ram_size; }
    uint32_t page_generation(unsigned int page) const { return page < PAGES ? m_page_gen[page] : 0; }
    // Physical byte writes update the page generation, as do block transfers.
    void write_ram(unsigned int address, unsigned int value);
    void touch_page(unsigned int page) { if (page < PAGES) m_page_gen[page]++; }
    void touch_all() { for (uint32_t &g : m_page_gen) g++; }
    unsigned int control() const { return m_ctrl; }
    unsigned int halts() const { return m_halts; }
    unsigned int window_page(unsigned int n) const { return m_win[n & 15]; }

    // Debugger access to mapper registers and AZ memory. Ask
    // route() for read and write responses just as the mapper does.
    Memory * board_ram() const { return m_ram; }
    unsigned int active() const { return m_active; }
    unsigned int readonly() const { return m_ro; }
    unsigned int shadow() const { return m_shadow; }
    unsigned int copy130() const { return m_copy130; }
    unsigned int copy716() const { return m_copy716; }
    bool starting() const { return m_start; }
    bool smk_flag() const { return m_smk_flag; }
    bool window_readonly(unsigned int n) const { return window_ro(n & 15); }
    const std::vector<Slot> & rom_slots() const { return m_slots; }
    const std::string & logo_file() const { return m_logo; }

    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_azbk(InterfaceManager *im, EmulatorConfigDevice *cd);
