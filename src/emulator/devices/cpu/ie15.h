// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Microprogrammed processor (МПУ) of the 15ИЭ-00-013 terminal

#pragma once

#include "emulator/core.h"

// The МПУ of the 15ИЭ-00-013 terminal uses discrete logic (board
// ЩЦМ3.662.752) at 3.08 MHz, one instruction per clock (15ИЭ ТО §5.2).
// It has 4 KiB of program ROM, an 8-bit accumulator, 32 registers
// of 12 bits in two pages (upper four bits hold the return address
// page), carry and an ALU buffer (БАЛУ) with an A=B latch set when all
// ALU outputs are high (377 octal). See ТО table 7 for the instruction
// set. Behaviour follows MAME (src/devices/cpu/ie15) except for БАЛУ.
//
// БАЛУ follows Alex_K's instruction table (zx-pk.ru, thread 36791).
// Per ТО §6.1.1.2 the ALU buffer drives the data bus. ALU results pass
// through it to the accumulator or a register. ADD, RAL, RAR, DSR, 05x,
// LLA, AND, XOR, LDA and CS (A - R - 1) update it. LDC, LCA, jumps,
// flag operations, STA and OTA leave it intact. STA and OTA output БАЛУ,
// so they see the result of DSR or CS even after an intervening LCA.
// The firmware relies on this for left movement on the status line.
// After DSR R9 (0x544) the firmware jumps to 0x512 where STA R5 saves
// the new marker position (Alex_K). Using A as in MAME stored 26 from LCA
// and moved the marker one character at a time, stopping between digits.
//
// The mapper handles LLA/OTA on ports 00-17 and SFC/SFS conditions
// 0-4 and CFL/SFL flags 0-7 on ports 20-27 (write 0 or 1).
// The CPU handles exceptions internally. Port 07 reads 377,
// OTA 16/17 select the register page, condition 5 tests bit 7
// of БАЛУ, 6 tests carry and 7 is false. CFL/SFL 5 clear carry.
//
// The terminal is independent of the host computer's
// warm reset. Its CPU starts at zero only on power-up.
//
// At three million single-clock instructions per second the
// emulator loop would cost more than the instructions. execute()
// batches instructions up to the next port access, which starts
// the following batch. Only port accesses affect terminal devices.
// Delivering all elapsed clocks together lets each access see
// the same raster, serial line and keyboard state as single
// stepping. Another processor may observe this domain up to one
// batch late. The debugger executes one instruction at a time.
class IE15CPU: public CPU
{
private:
    uint16_t m_pc = 0;
    uint8_t m_a = 0;
    uint8_t m_b = 0;                // БАЛУ
    bool m_cf = false;
    bool m_zf = false;              // A=B latch, updated with БАЛУ
    bool m_rf = false;              // register page (D30)
    uint16_t m_regs[32];

    static const unsigned BATCH = 64;   // maximum instructions per batch
    static bool port_op(unsigned op);   // accesses a mapped port

    uint8_t fetch();
    uint8_t arg() { return (uint8_t)mm->read(m_pc) & 0xFF; }
    uint8_t reg_lo(unsigned r) const { return (uint8_t)m_regs[(m_rf ? 16 : 0) + r]; }
    uint16_t reg(unsigned r) const { return m_regs[(m_rf ? 16 : 0) + r]; }
    void set_reg(unsigned r, uint16_t v) { m_regs[(m_rf ? 16 : 0) + r] = v & 0xFFF; }
    void set_b(uint8_t v) { m_b = v; m_zf = (v == 0xFF); }
    void set_a(uint8_t v) { m_a = v; set_b(v); }
    void skip();
    void execute_one(uint8_t op);
    void core_reset();

protected:
    unsigned int get_pc() override { return m_pc; }

public:
    IE15CPU(InterfaceManager *im, EmulatorConfigDevice *cd);

    void reset(bool cold) override;
    unsigned int execute() override;
    unsigned int read_mem(unsigned int address) override;
    void write_mem(unsigned int address, unsigned int data) override;
    unsigned int get_command() override;

    std::vector<std::pair<std::string, std::string>> get_registers() override;
    std::vector<std::pair<std::string, std::string>> get_flags() override;
    void set_context_value(const std::string &name, unsigned int value) override;
    bool set_flag(const std::string &name, bool value) override;
    unsigned int register_radix() const override { return 8; }
    DisAsm * create_disasm(const std::string &data_path, emulator::Result &res) override;

    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_ie15_cpu(InterfaceManager *im, EmulatorConfigDevice *cd);
