// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 OpenAI <support@openai.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 register file, paired windows and selective DRAM writes.

#pragma once

#include "emulator/core.h"

// P1/P3 address addition and the module wiring cannot be expressed by a
// page-mapper: the 1 MiB installation occupies two non-contiguous bus banks.
// RAM owns the bytes; this device owns only the register file and write enables.
class PK11MMU : public AddressableDevice
{
    Interface i_mode;
    RAM *m_ram = nullptr;
    uint8_t *m_bytes = nullptr;
    MemoryMapper *m_mapper = nullptr;
    unsigned int m_size = 0;
    uint16_t m_hr[8]{};
    uint16_t m_ur[8]{};
    unsigned int m_pages[2][16]{}; // physical 4 KiB bases, USER then HALT
    unsigned int m_reads = 0, m_writes = 0, m_register_writes = 0, m_denied_hr = 0;
    unsigned int m_last[5]{};     // VA, PA, width, data, enabled data bits

    bool halted() const { return i_mode.linked != 0 && (i_mode.value & 1) != 0; }
    static bool is_register(unsigned int address);
    static bool is_ram(unsigned int address);
    uint16_t reg(unsigned int address) const;
    uint16_t window(unsigned int address) const;
    void rebuild(unsigned int mode, unsigned int window);
    void rebuild();
    void write_register(unsigned int address, unsigned int value, unsigned int width);
    void write_memory(unsigned int address, unsigned int value, unsigned int width, bool force);
    void routes_changed();

public:
    PK11MMU(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void interface_callback(unsigned int id, unsigned int value, unsigned int old) override;
    unsigned int route(unsigned int address, unsigned int mode) override;
    unsigned int get_value(unsigned int address) override;
    unsigned int get_direct(unsigned int address) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force = false) override;
    void set_value_word(unsigned int address, unsigned int value, bool force = false) override;
    bool debug_writable(unsigned int address) const override;

    // Shared by CPU windows, future beam DMA and physical debugger reads.
    // ~0u is an absent pair, which answers with model zero, not a bus timeout.
    unsigned int physical_offset(unsigned int address) const;
    unsigned int physical_byte(unsigned int address) const;
    unsigned int physical_address(unsigned int address) const;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    void state_restored() override;
};

ComputerDevice *create_pk11_mmu(InterfaceManager *im, EmulatorConfigDevice *cd);
