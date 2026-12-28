// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: AZBK controller of the БК (MAXIOL): VGA timebase, video registers, frame timer, header

#pragma once

#include <cstdint>

#include "emulator/core.h"
#include "azbk_blitter.h"

class AZBK;
class AZBKDisplay;

// Effective register values for one scan line
struct AZBKLineState {
    unsigned int mode;          // 177230 latched for the frame
    unsigned int pages[3];      // layers 0 (top), 1 and 2
    unsigned int vscroll[3];
    unsigned int hscroll[3];
    unsigned int legacy_pal;    // four-colour palette from 177662
    bool quarter;               // 177664 bit 9 clear shows a quarter of the БК screen
};

// AZBK VGA controller. Raster 1024x768 at 60 Hz (65 MHz, 1344 dots per
// line, 806 lines per frame per MAXIOL's VESA table in thread 5556).
// Mode, layers, scrolling and palette at 177230-177256. Vector
// 100 timer runs at VGA frame rate or 48.8 Hz divided from 65 MHz
// (177346 bits 2-3). Blitter at 177270/177272 and LFSR at 177550.
//
// Observe writes to 177662/177664 via through. The high byte of 177662
// selects the four-colour palette and layer 0 page (034 or 4). Register
// 177664 sets layer 0 vertical scroll and extended memory (bit 9).
//
// Run 1:1 with the CPU and convert clocks to 65 MHz
// dots internally (frequency). The frame source
// pulses irq high for one line starting at line 769.
//
// Parameters
// board      azbk device
// frequency  dot clock in Hz (65 MHz)
class AZBKVga: public AddressableDevice
{
public:
    static const unsigned int DOTS_PER_LINE = 1344;     // 1024 + 24 + 136 + 160
    static const unsigned int LINES = 806;              // 768 + 3 + 6 + 29
    static const unsigned int VISIBLE_LINES = 768;
    static const unsigned int IRQ_LINE = 769;           // frame interrupt and blitter start
    static const unsigned int DOTS_PER_FRAME = DOTS_PER_LINE * LINES;
    static const unsigned int DIV48 = 1331200;          // 65 MHz / 1331200 = 48.8 Hz
    static const unsigned int PALETTE_SIZE = 338;

    // Scroll buffer lengths in words from bits 15-12 of 177230 (clamp to 11)
    static const unsigned int ROLL_WORDS[12];

    unsigned int mode_reg() const { return m_mode; }

private:
    AZBK * m_board = nullptr;
    MemoryMapper * m_mapper = nullptr;
    AZBKDisplay * m_display = nullptr;
    Interface i_irq;

    uint64_t m_dot_freq = 65000000;
    uint64_t m_acc = 0;                 // remainder of CPU clocks times dot frequency
    uint64_t m_ticks = 0;               // dots since power-up
    unsigned int m_dot = 0;             // dot within frame
    unsigned int m_div48 = 0;           // 48.8 Hz divider
    unsigned int m_irq_left = 0;        // dots until IRQ release
    uint64_t m_frames = 0;
    uint64_t m_irqs = 0;

    // Registers
    unsigned int m_mode = 012100;       // 177230
    unsigned int m_page[3]{};           // layers 0 (top), 1 and 2 at 177232, 177240, 177242
    unsigned int m_vscroll[3]{};        // layers 0, 1 and 2 at 177250, 177246, 177244
    unsigned int m_hscroll[3]{};        // layers 0, 1 and 2 at 177252, 177254, 177256
    unsigned int m_pal_index = 0;       // 177234
    uint16_t m_palette[PALETTE_SIZE]{}; // R5G5B5
    unsigned int m_legacy_pal = 0;      // 177662 bits 8-11
    bool m_extended = false;            // 177664 bit 9 clear shows a quarter screen
    AZBKBlitter m_blit{nullptr};        // 177270, 177272
    // Start blitter timing at the CPU write.
    // Exclude clocks of the instruction issuing the start.
    bool m_blit_was_busy = false;
    bool m_blit_hold = false;
    unsigned int m_halts_seen = 0;      // low HALT resets blitter
    uint32_t m_palette_version = 0;     // increment on each palette write

    // Latch mode, vertical scroll and quarter screen at frame start.
    // With mode bit 11 also latch pages and horizontal scroll.
    unsigned int m_f_mode = 012100;
    unsigned int m_f_pages[3]{};
    unsigned int m_f_vscroll[3]{};
    unsigned int m_f_hscroll[3]{};
    bool m_f_quarter = false;
    void latch_frame();

    // 177550 models a 128-bit LFSR clocked at 65 MHz. Software sees a new word
    // per access without seeing the taps. Use xorshift128 and elapsed dots.
    uint32_t m_lfsr[4]{};

    void advance(unsigned int dots);
    void frame_event();
    void line_event(unsigned int line);
    void raise_irq();
    // Dots to timer event, including next line start if lines is set
    unsigned int dots_to_event(bool lines) const;

    unsigned int read_register(unsigned int address, bool direct);
    void write_register(unsigned int address, unsigned int value, bool word);

public:
    AZBKVga(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    unsigned int clocks_to_event() const override;
    bool has_clock_events() const override { return true; }

    unsigned int get_value(unsigned int address) override;
    unsigned int get_direct(unsigned int address) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    static void default_palette(uint16_t * palette);

    // Display interface
    void attach_display(AZBKDisplay * display) { m_display = display; }
    AZBK * board() const { return m_board; }
    void line_state(AZBKLineState &s) const;
    const uint16_t * palette() const { return m_palette; }
    uint32_t palette_version() const { return m_palette_version; }

    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_azbk_vga(InterfaceManager *im, EmulatorConfigDevice *cd);
