// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Юниор ФВ-6506 expansion RAM and DMA transfers

#pragma once

#include "emulator/core.h"

class I8257;

// Юниор expansion RAM (up to seven 64 KiB blocks) is outside
// CPU space. Only paired ВТ57 DMA channels 0/1 can reach it.
// Active-low bits 0-2 of system ВВ55 port C select the block.
// The direction latch at port $50 chooses the block side.
// Hardware channel count mode bits specify read and write roles.
// The model uses the latch for the direction programmed by МОНИТОР.
//
// Watch port $50 and the ВТ57 mode register. Enabling
// channels 0 and 1 together commands a copy. Use hold
// to keep the processor off the bus during the transfer.
class UniorMemory: public AddressableDevice
{
private:
    Interface i_block;              // Channel 0 block number bits
    // Optional second select line for machines where
    // the register containing the block number determines
    // direction. Юниор has one number and a port $50 latch.
    // No shipped machine uses this line. Арго has its own
    // argo-memory
    Interface i_block2;

    AddressableDevice * Main = nullptr;
    AddressableDevice * Ext = nullptr;
    I8257 * DMA = nullptr;

    unsigned int m_blocks = 1;
    unsigned int m_block_mask = 0x07;   // Block number bits in register
    unsigned int m_block_shift = 0;
    bool m_block_invert = true;         // Active low as on Юниор
    unsigned int m_direction = 0;   // Port $50 latch
    unsigned int m_last_block = 0;  // Last block transferred
    unsigned int m_last_count = 0;
    uint64_t m_transfers = 0;
    uint64_t m_bytes = 0;

    unsigned int block_of(const Interface &i) const;
    unsigned int selected_block() const;
    unsigned int direction() const;
    unsigned int ext_read(unsigned int block, unsigned int address);
    void ext_write(unsigned int block, unsigned int address, unsigned int value);
    void run_transfer();

public:
    UniorMemory(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;

    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_unior_memory(InterfaceManager *im, EmulatorConfigDevice *cd);
