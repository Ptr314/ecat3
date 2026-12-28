// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: AZBK controller of the БК (MAXIOL): the blitter, header

#pragma once

#include <cstdint>
#include <vector>

class AZBK;
class StateWriter;
class StateReader;

// AZBK blitter per MAXIOL thread 5556 (2025-05-26 revision
// for firmware 19b1). Fetch up to 511 eight-word commands
// from the page selected by 177272. Start after visible video
// at line 769 or manually with bit 12 in manual mode (bit 14).
// Process 24-bit AZ word addresses concurrently with the CPU.
//
// Word 1 holds high address bytes (SRC 15-8, DST 7-0), words 2 and 3
// hold SRC and DST. Word 4 bits 0/1 read SRC/DST, 2 NOP, 5-3 operation,
// 6 byte swap, 9/10 X/Y mirror. Word 5 gives width in words minus
// one (low) and rows (high). Word 6 low gives DST row increment.
// Word 7 adds Y * 256 to DST. Word 8 low holds fill or transparent
// SRC, high transparent DST (transparent SRC for operation 5).
// Byte masks follow MAXIOL Verilog. DST steps right per word (left
// with X mirror), then adds the increment (subtracts with Y mirror),
// matching examples 79 = 128 - 49 and 177 = 128 + 49. SRC is linear.
//
// Costs inferred from MAXIOL's 60x60 sprite on 19b1 in 65 MHz dots.
// A word write costs 12.28 (fill, 2940 sprites/s), a read 1.26
// (copy, 2667). Fully masked words skip writes. No VGA fetch
// penalty modelled (MAXIOL measured 4-9% slowdown with layers).
class AZBKBlitter
{
public:
    // Costs in hundredths of a 65 MHz dot
    unsigned int write_cost = 1228;
    unsigned int read_cost = 126;

    explicit AZBKBlitter(AZBK * board): m_board(board) {}
    void set_board(AZBK * board) { m_board = board; }

    void reset();                                   // B_HALT_L clears the register and stops all work
    unsigned int read_control() const;              // 177270
    void write_control(unsigned int value);
    unsigned int page() const { return m_page; }
    void write_page(unsigned int value) { m_page = value & 017777; }

    void frame_end();                               // automatic start at line 769
    void run(unsigned int dots);                    // advance by this many dots
    bool busy() const { return m_busy; }

    uint64_t words() const { return m_words; }      // words processed since power-up
    uint64_t ticks() const { return m_ticks; }      // dots spent busy

    void save_state(StateWriter &w) const;
    void load_state(const StateReader &r);

private:
    AZBK * m_board;

    unsigned int m_count = 0;       // 177270 bits 0-8
    bool m_manual = false;          // bit 14
    unsigned int m_page = 0;        // 177272
    bool m_busy = false;            // bit 15
    bool m_reading = false;         // bit 9, fetching packet into buffer

    std::vector<uint16_t> m_packet; // fetched packet
    unsigned int m_packet_words = 0;    // packet words already fetched
    unsigned int m_cmd = 0;         // current command index
    bool m_cmd_loaded = false;
    unsigned int m_op = 0;
    uint32_t m_src = 0, m_dst = 0, m_row_dst = 0;
    unsigned int m_width = 0, m_rows = 0, m_inc = 0;
    unsigned int m_col = 0, m_row = 0;
    unsigned int m_const = 0;

    int64_t m_budget = 0;           // available hundredths of a dot
    uint64_t m_words = 0;
    uint64_t m_ticks = 0;

    void start();
    void stop();
    bool load_command();
    unsigned int step_word();       // process one word and return its cost
    uint16_t read_word(uint32_t address) const;
    void write_word(uint32_t address, uint16_t value, unsigned int keep);
};
