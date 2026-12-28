// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Арго ФВ-6511 memory mapping and DMA transfers

#pragma once

#include "emulator/core.h"

class I8257;

#define ARGO_LOG_SIZE 16

// D6 (К555ИР26) holds four 4-bit memory configuration
// registers. Port address bits A3 and A4 select the
// write cell ($A1, $A9, $B1, $B9). /BUSAK and /DRQ0
// select the active cell for the CPU, DMA channel
// 0 or the remaining channels. The CPU cell depends
// on the instantaneous /DRQ0 level, so software
// writes both $B1 and $B9 (TCP/M loader at $0105).
//
// Transfers use two maps. МОНИТОР programs one channel
// with $61 and adds a block number in bits 1-3 of $61
// for the other. It copies between the resulting address
// spaces at $FA18 and $FA36 (entry points $F818 and $F81B).
//
// CPU and DMA translations differ. The board
// and firmware give the following evidence.
//
//   The CPU uses D42 (MEMCFG, a 32-byte К155РЕ3 on
//   the schematic). The top two address bits and three
//   configuration bits select replacement high address bits
//   and a bank within the main 128 KiB. Row $61 maps
//   the first bank unchanged. Row $63 keeps pages 0 and 1
//   in place and maps page 3 to the second bank. This is
//   the font RAM that МОНИТОР fills at $F800 ($FC56-$FC81).
//   The TCP/M loader at $0105, $39AB and $7804 confirms
//   pages 0 and 1 stay put. It selects the same mapping
//   with $43 and continues executing from those RAM pages.
//
//   DMA selects a whole expansion bank by block number, with
//   zero for main memory. The eight PROM rows provide no seven
//   distinct TCP/M blocks. Block 1 would alias main page zero
//   and the first RAM disk transfer would overwrite the OS.
//   This suggests the expansion board decodes the number
//   independently of D42. The expansion RAM sheet is missing
//   from the available schematic, so this remains an inference.
//
// Handle the copy here because the emulated ВТ57 lacks memory-to-memory
// transfers and this is the only path to expansion RAM. Enabling
// channels 0 and 1 together starts the copy. The CPU waits
// for bus release. МОНИТОР writes $A9 immediately after starting
// DMA ($FA66-$FA6A) and expects the transfer to have finished.
class ArgoMemory: public AddressableDevice
{
private:
    AddressableDevice * Memory = nullptr;   // Main memory and all expansion blocks
    AddressableDevice * Map = nullptr;      // 32-byte MEMCFG PROM
    I8257 * DMA = nullptr;

    // Register file cells active for CPU and DMA channels
    Interface i_cpu;
    Interface i_dma0;
    Interface i_dma1;

    unsigned int m_cfg_bits[3]  = {1, 3, 2};    // Configuration bits to index
    unsigned int m_page_bits[2] = {0, 1};       // PROM output bits to page
    unsigned int m_bank_bit = 7;                // PROM output bit to bank
    bool m_bank_invert = true;                  // one selects first bank

    unsigned int m_block_mask = 0x0E;           // Block number bits
    unsigned int m_block_shift = 1;
    unsigned int m_blocks = 8;                  // Block count including main memory
    unsigned int m_ext_base = 0x20000;          // Start of block 1

    // Cache all four pages since every CPU memory access
    // needs translation. With an unchanged register
    // the lookup costs a comparison and addition.
    mutable unsigned int m_cpu_value = 0;
    mutable unsigned int m_cpu_pages[4] = {0, 0, 0, 0};
    mutable bool m_cpu_valid = false;

    // Recent transfers with both channel blocks, logical source
    // and destination, length and actual physical addresses
    struct LogEntry { unsigned int blk0, blk1, addr0, addr1, count, phys0, phys1; };
    LogEntry m_log[ARGO_LOG_SIZE];
    unsigned int m_log_count = 0;

    uint64_t m_transfers = 0;
    uint64_t m_bytes = 0;
    unsigned int m_last_count = 0;

    emulator::Result read_bits(EmulatorConfigDevice *cd, const std::string &name,
                               unsigned int *bits, unsigned int count);
    unsigned int config_index(unsigned int value) const;
    unsigned int block_of(const Interface &i) const;
    unsigned int translate(unsigned int address, unsigned int value) const;
    unsigned int translate_cpu(unsigned int address) const;
    unsigned int translate_dma(unsigned int address, unsigned int block) const;
    void run_transfer();

public:
    ArgoMemory(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    unsigned int get_value(unsigned int address) override;
    unsigned int get_direct(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;

    void state_restored() override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_argo_memory(InterfaceManager *im, EmulatorConfigDevice *cd);
