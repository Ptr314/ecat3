// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Электроника МС 0585 slot-mounted МС 1702 coprocessor with К1810ВМ86

#pragma once

#include <vector>

#include "emulator/core.h"
#include "emulator/devices/cpu/i8086.h"

// Separate 8086 computer (ТО 3.098.002) with 512 KiB RAM, ROM
// at FC000 and 16 KiB video RAM at B8000. It waits for the host
// to handle I/O and video writes. RAM and ROM are separate devices.
// This module handles slot registers, video RAM and transfers.
//
// Host CPU interface (ТО table 2, word offsets)
// 0  Read test ROM byte through address counter, write triggers NMI.
// 2  Read status word, write resets counter.
// 4  Read cycle address A0-A15, write RES, INTR and vector.
// 6  Read data to finish a write or supply data to finish a read.
//    Data is inverted in both directions (BA1M and EMUL.TSK).
//
// Status (table 3) bits 0 ВНЕ, 1 no reset, 2 no video write,
// 3 no wait, 4 INTR, 5 no HALT, 6 no write, 7 no I/O read.
// Bits 7 and 6 reach the bus as ЗОА and ЗОБ (~irqa and ~irqb).
//
// Latch a write immediately and stall the 8086 at the next
// instruction boundary until accepted (I8086Gate::ready).
// Detect reads before execution and raise ЗОА. Execute IN when
// data arrives (I8086Gate::input), deferring interrupts until
// it finishes. The host sees equivalent cycles. Odd-port words
// use one cycle despite hardware taking two. Odd video words
// require two writes in one instruction, hence the queue.
class E85Mc1702: public AddressableDevice, public I8086Gate, public WaitSource
{
public:
    enum { VRAM_SIZE = 16384, PORT_VRAM = 0x20000 };

private:
    Interface i_irqa;               // ЗОА for I/O read
    Interface i_irqb;               // ЗОБ for I/O or video write
    Interface i_init;
    Interface i_res;
    Interface i_intr;
    Interface i_nmi;
    Interface i_vector;
    Interface i_inta;

    i8086 * m_cpu = nullptr;
    AddressableDevice * m_test_rom = nullptr;
    std::vector<uint8_t> m_vram;
    unsigned int m_intr_delay = 0;  // 8086 clocks from INTR write to acceptance

    struct Write { uint16_t address; uint16_t data; bool word; bool vram; };
    enum { QUEUE = 8 };
    Write m_queue[QUEUE];
    unsigned int m_head = 0;
    unsigned int m_count = 0;

    unsigned int m_rom_counter = 0;
    unsigned int m_control = 0;
    bool m_res = true;
    bool m_intr = false;

    bool m_reading = false;         // ЗОА asserted, awaiting host data
    bool m_read_done = false;       // data available for IN
    uint16_t m_read_data = 0;
    uint16_t m_address = 0;         // cycle address held by D22 and D23
    uint16_t m_data = 0;            // cycle data
    bool m_word = false;

    unsigned int m_reads = 0;
    unsigned int m_writes = 0;
    unsigned int m_vram_writes = 0;
    unsigned int m_nmis = 0;
    unsigned int m_ints = 0;

    // Host trace records direction, register, value and cycle
    // address. Omit test ROM and consecutive identical status reads.
    struct TraceEntry { uint16_t kind; uint16_t reg; uint16_t value; uint16_t address; };
    TraceEntry m_trace[1024] = {};
    unsigned int m_trace_next = 0;
    void trace(unsigned int kind, unsigned int reg, unsigned int value);

    void init_board();
    void update_lines();
    void set_res(bool on);
    void next_write();
    void push_write(uint16_t address, uint16_t data, bool word, bool vram);
    void end_read(unsigned int value);
    unsigned int status() const;
    unsigned int read_reg(unsigned int reg, bool peek);
    void write_reg(unsigned int reg, unsigned int value);

public:
    E85Mc1702(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;
    unsigned get_direct(unsigned address) override;

    // I8086Gate
    bool gate_ready() override;
    bool gate_input(uint16_t port, bool word) override;
    uint16_t gate_in(uint16_t port, bool word) override;
    void gate_out(uint16_t port, uint16_t value, bool word) override;

    // ДОЗУ wait states via board RAM wait setting. ROM and video RAM reply immediately.
    unsigned int wait_states(unsigned int address, bool write, unsigned int offset) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_e85_mc1702(InterfaceManager *im, EmulatorConfigDevice *cd);
