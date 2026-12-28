// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: СМК-512 memory board of the БК (AltPro), header

#pragma once

#include "emulator/core.h"
#include "bk_memory.h"

// СМК-512 (АльтПро) FPGA replica with 512 KiB RAM and 4 KiB BIOS ROM
// in the БК0010-01 and БК0011М window 100000-177777. Separate bk-fdc
// and uknc-hdd devices model the onboard floppy and hard disk controllers.
//
// Each 32 KiB page holds eight 4 KiB segments. Write MOV
// #6 then MOV mode+page to floppy register address 177130.
// Low nibble 0110 arms the latch for the following write.
// Bits 4-6 select eight modes (table in .cpp). Bits 10,
// 2, 3 and 0 select the page. Bit 2 of any write inhibits
// reads of 177130 and 177132 until a later write clears it.
//
// A single routed = 1 range covers 100000-177777. At each
// address route() chooses board, host memory or no reply.
// The board can overlay or disable the БК0010 monitor,
// БК0011М БОС ROM and upper RAM. On the replica board
// memory overrides host ROM and RAM reads and combines with
// I/O registers by OR. Writes reach all selected devices.
//
// Parameters
// ram      512 KiB board RAM
// rom      4 KiB BIOS ROM
// machine  bk10 or bk11 selects which host memories can be disabled
class SMK512: public AddressableDevice
{
public:
    static const unsigned int OFF_HIGH = 077000;
    static const unsigned int MODE_SHIFT = 4;
    static const unsigned int SEGMENTS_PER_PAGE = 8;

    // Decoded 177130. Both bus cycles and inspection use this mapping.
    struct Layout {
        unsigned int mode, page;   // mode 0..7, page 0..15
        // ROM inhibits a bus write, NONE leaves it to the underlying machine.
        int source(unsigned int offset, unsigned int access) const;

    private:
        int segment(int src) const { return src < 0 ? src : (int)(page * SEGMENTS_PER_PAGE) + src; }
    };

private:
    Memory * m_ram = nullptr;
    Memory * m_rom = nullptr;
    bool m_bk11 = false;

    // Avoid per-byte dispatch for bounded accesses to smk-ram and smk-rom.
    // ROM reads are passive. Only plain RAM bypasses handlers.
    uint8_t * m_ram_buf = nullptr;
    const uint8_t * m_rom_buf = nullptr;

    // Mode changes affect route(). Notify the mapper
    // via routing_changed() to discard decoded pages.
    MemoryMapper * m_mapper = nullptr;

    unsigned int m_value = 0160;    // latched mode and page
    Layout m_layout = decode(m_value);
    bool m_strobe = false;          // previous 177130 write was strobe 0110
    bool m_rd_off = false;          // bit 2 inhibits 177130/177132 reads

    static Layout decode(unsigned int value);
    void set_register(unsigned int value);
    bool base_disabled(unsigned int segment) const { return machine_disabled(m_layout.mode, segment); }
    void write_177130(unsigned int value);
    unsigned int read_byte(unsigned int offset, bool direct);
    void write_byte(unsigned int offset, unsigned int value);

public:
    unsigned int latched() const { return m_value; }
    Layout layout() const { return m_layout; }
    bool read_off() const { return m_rd_off; }
    bool machine_disabled(unsigned int mode, unsigned int segment) const;
    // Host memory at an unoccupied offset, or
    // nullptr when absent or disabled by the board.
    AddressableDevice * machine_device(unsigned int mode, unsigned int offset);
    Memory * board_ram() const { return m_ram; }
    Memory * board_rom() const { return m_rom; }

    SMK512(InterfaceManager *im, EmulatorConfigDevice *cd);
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

ComputerDevice * create_smk512(InterfaceManager *im, EmulatorConfigDevice *cd);
