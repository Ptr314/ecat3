// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 register file, paired windows and selective DRAM writes.

#pragma once

#include "emulator/core.h"

// P1/P3 address addition and the module wiring cannot be expressed by a
// page-mapper: the 1 MiB installation occupies two non-contiguous bus banks.
// RAM owns the bytes; this device owns only the register file and write enables.
class PK11MMU : public AddressableDevice, public BusObserver
{
    Interface i_mode;
    Interface i_ioint, i_pc, i_pc_enable;
    Interface i_halt, i_pb, i_virq;
    RAM *m_ram = nullptr;
    uint8_t *m_bytes = nullptr;
    MemoryMapper *m_mapper = nullptr;
    unsigned int m_size = 0;
    uint16_t m_hr[8]{};
    uint16_t m_ur[8]{};
    unsigned int m_pages[2][16]{}; // physical 4 KiB bases, USER then HALT
    unsigned int m_reads = 0, m_writes = 0, m_register_writes = 0, m_denied_hr = 0;
    unsigned int m_last[5]{};     // VA, PA, width, data, enabled data bits
    unsigned int m_ef = 3;       // EF1:EF0 pin levels, active low
    unsigned int m_captures = 0, m_last_capture = 0;
    bool m_raw_halt = false, m_virtual_cycle = false;
    unsigned int m_trace_left = 0;
    std::vector<unsigned int> m_trace;

    bool halted() const { return i_mode.connected_bits() != 0 && (i_mode.value & 1) != 0; }
    static bool is_register(unsigned int address);
    static bool is_ram(unsigned int address);
    uint16_t reg(unsigned int address) const;
    uint16_t window(unsigned int address) const;
    void rebuild(unsigned int mode, unsigned int window);
    void rebuild();
    void write_register(unsigned int address, unsigned int value, unsigned int width);
    void write_memory(unsigned int address, unsigned int value, unsigned int width, bool force);
    void routes_changed();
    unsigned int pc_pins() const;
    unsigned int pb_pins() const;
    void update_signals();
    void trace(unsigned int event, unsigned int address = 0, unsigned int data = 0,
               unsigned int width = 0, unsigned int flags = 0);

public:
    PK11MMU(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void interface_callback(unsigned int id, unsigned int value, unsigned int old) override;
    unsigned int route(unsigned int address, unsigned int mode) override;
    unsigned int get_value(unsigned int address) override;
    unsigned int get_direct(unsigned int address) override;
    unsigned int get_direct_word(unsigned int address) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force = false) override;
    void set_value_word(unsigned int address, unsigned int value, bool force = false) override;
    bool debug_writable(unsigned int address) const override;
    void bus_address(unsigned int address, bool write, unsigned int width,
                     bool continuation, bool reply) override;
    void bus_complete(unsigned int address, bool write, unsigned int width,
                      unsigned int data, bool reply) override;

    // Shared by CPU windows, beam DMA and physical debugger reads.
    // ~0u is an absent pair, which answers with model zero, not a bus timeout.
    unsigned int physical_offset(unsigned int address) const;
    unsigned int physical_byte(unsigned int address) const;
    // Two little-endian DMA words from the aligned group containing address.
    uint32_t physical_pair(unsigned int address) const;
    unsigned int physical_address(unsigned int address) const;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    void state_restored() override;
};

ComputerDevice *create_pk11_mmu(InterfaceManager *im, EmulatorConfigDevice *cd);
