// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: А16М floppy controller memory of the БК (AltPro), header

#pragma once

#include "emulator/core.h"
#include "bk_memory.h"

// А16М (АльтПро) disk controller memory. Four 4 KiB segments of RAM (16 KiB
// total) and a 4 KiB driver ROM share the 100000-177777 window on БК0010-01
// and БК0011М. A separate bk-fdc handles the floppy registers at 177130-177133.
//
// As on СМК, write MOV #6, MOV mode and MOV #0 to 177130.
// The original detects bits 1 and 2 as the strobe (gid
// tests with #7). Bits 4-6 select one of eight modes (table
// in .cpp). On every write bit 2 inhibits reads of 177130
// and 177132. Bit 3 enables БК0010-01 BASIC ROM (BAS1/BAS2)
// until cleared by another write. The configuration
// connects basic to a mapper ~config bit to select BASIC.
//
// A single routed = 1 range covers 100000-177777. For each
// address route() chooses board, host memory or no response.
// Besides overlaying host memory the board can disable the
// БК0010 monitor, БК0011М БОС ROM and upper RAM. Board reads
// override БК0011М RAM and combine with БОС ROM by OR. Writes
// to board RAM also reach underlying host RAM when enabled.
//
// Parameters
// ram      16 KiB board RAM
// rom      4 KiB driver ROM
// machine  bk10 or bk11 selects which host memories can be disabled
class A16M: public AddressableDevice
{
private:
    Interface i_basic;              // high enables БК0010-01 BASIC ROM (bit 3)

    Memory * m_ram = nullptr;
    Memory * m_rom = nullptr;
    bool m_bk11 = false;

    // Avoid per-byte dispatch for bounded board accesses. ROM reads are
    // passive. Only plain RAM bypasses handlers, with device calls otherwise.
    uint8_t * m_ram_buf = nullptr;
    const uint8_t * m_rom_buf = nullptr;

    // Mode changes affect route(). Notify the mapper
    // via routing_changed() to discard decoded pages.
    MemoryMapper * m_mapper = nullptr;

    unsigned int m_value = 0160;    // latched mode code
    bool m_strobe = false;          // previous 177130 write was a strobe
    bool m_rd_off = false;          // bit 2 inhibits reads at 177130/177132
    bool m_basic = false;           // last bit 3, БК0010-01 BASIC

    unsigned int mode_index() const { return (m_value >> 4) & 7; }
    void set_register(unsigned int value);
    void write_177130(unsigned int value);
    int write_source(unsigned int offset) const;
    bool base_disabled(unsigned int segment) const;
    AddressableDevice * machine_device(unsigned int offset);
    unsigned int read_byte(unsigned int offset, bool direct);
    void write_byte(unsigned int offset, unsigned int value);

public:
    // Physical RAM segment, BKMemory::ROM or BKMemory::NONE.
    int read_source(unsigned int offset) const;
    Memory * board_ram() const { return m_ram; }

    A16M(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;

    unsigned int route(unsigned int address, unsigned int mode) override;
    unsigned int get_value(unsigned int address) override;
    unsigned int get_direct(unsigned int address) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    bool debug_writable(unsigned int address) const override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_a16m(InterfaceManager *im, EmulatorConfigDevice *cd);
