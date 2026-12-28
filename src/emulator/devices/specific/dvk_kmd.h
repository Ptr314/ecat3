// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ДВК MY floppy controller board (КМД 3.057.136): the link between its own processor and the machine

#pragma once

#include "emulator/core.h"
#include "emulator/devices/common/virq_line.h"

// MY (КМД 3.057.136) has a 4 MHz К1801ВМ1, 8 KiB ROM
// at 0 (firmware 255 here, 091/092 for other boards),
// 4 KiB RAM at 20000 and К1801ВП1-128 (bk-fdc) at 177130.
// Firmware reads, writes, formats and reads tracks.
// This device links the board to the host, as in MAME
// (dvk_kmd.cpp).
//
// Host side (172140-172143, no base offset)
// 172140 MYCSR bit 0 go, 1-4 command, 5 done, 6 interrupt enable,
//        7 data request (TR), 8-13 address bits 16-21, 14 reset,
//        15 error.
// 172142 MYDR parameter block address or error. Writing clears TR.
// Go latches the command, clears done and waits for firmware.
// Rising done with interrupts enabled requests vector 170.
//
// Controller CPU side (ranges with base offsets)
// kmd[0100]    177100/177102 expose the same registers. Firmware
//              sets done, error and TR and writes MYDR.
// kmd[0110]    177716 reads board mode 010000 plus SA1 switches
//              (switches defaults to 1 for a read of 010001).
// kmd[0400000] 40000-77777 maps 16 KiB of host memory. MYDR low
//              supplies address bits 14-21. Firmware combines buffer
//              bits 14-15 and MYCSR address bits 16-21. MAME uses only
//              bits 0-1 for a 16-bit window. Two ВП1-095 hold the bits.
//              Jumpers S1-S6 connect 16-21 to the bus. Set address_bits
//              to _22 for a 22-bit bus and _16 otherwise.
// Host INIT (~init) raises board IRQ2 (~local_init), letting firmware
// return to its initial state.
class DVKKMD: public AddressableDevice
{
private:
    Interface i_virq;
    Interface i_vector;
    Interface i_virq_in;
    Interface i_vector_in;
    VirqLine m_irq;
    Interface i_iako;
    Interface i_init;               // Host INIT
    Interface i_local_init;         // IRQ2 pulse to board CPU

    MemoryMapper * m_host = nullptr;
    unsigned m_vector = 0170;
    unsigned m_switches = 1;        // SA1 bits 0-1 of 177716
    uint32_t m_address_mask = 0177777;

    unsigned m_cr = 0;
    unsigned m_go = 0;
    unsigned m_dr = 0;
    bool m_pending = false;
    bool m_pulse = false;

    unsigned m_commands = 0;
    unsigned m_dma_reads = 0;
    unsigned m_dma_writes = 0;

    void update_irq();
    void set_done(bool done);
    uint32_t host_address(unsigned offset) const;

public:
    DVKKMD(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;
    unsigned get_direct(unsigned address) override;

    ConfigFields get_config_fields() override;
    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_dvk_kmd(InterfaceManager *im, EmulatorConfigDevice *cd);
