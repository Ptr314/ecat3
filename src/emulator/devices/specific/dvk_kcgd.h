// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: КЦГД (ДВК colour graphics display controller): video memory, registers, video output

#pragma once

#include <atomic>
#include <vector>

#include "emulator/core.h"
#include "emulator/devices/common/virq_line.h"
#include "emulator/devices/common/mouse.h"

class KCGDMouse;

// The КЦГД is a colour graphics terminal for the ДВК, replacing the КСМ.
// It has its own КМ1801ВМ2 CPU (7.7 MHz), firmware 181 or 182, an МС7004
// keyboard and a serial link to the ДВК. The ДВК CPU has no access to
// the terminal's video RAM. The configuration uses standard devices for
// the CPU, ROM and both ИРПС ports. KCGD models the board-specific logic.
//
// Video RAM holds 64K 17-bit words in 17 К565РУ5 chips. The КЦГД CPU uses
// the first 16K words as RAM at 000000-077777. The address and data registers
// at 160000 and 160002 give access to all 64K words. The pair repeats every
// four bytes through 163777. Both word and byte writes copy control bit 7
// into bit 16 of the word. When bit 16 is clear, the display draws eight
// 2-bit pixels. When set, it draws four double-width 4-bit pixels.
//
// КР1801ВП1-033 registers (167770-167776, octal)
//   167770   Bit 0 selects the line table and bit 1 enables interlace.
//            Bits 5 and 6 enable interrupts B (timer, vector 304) and
//            A (vector 300), respectively. RESET clears bits 0, 1, 5 and 6.
//            Bit 7 (REQA) is the XOR of bit 16 of the last word read
//            through 160002 and the current value of control bit 6.
//            Bit 15 is REQB (line counter output Q12). With the supplied
//            PROMs it toggles every 16 lines (about 1.02 ms at 492 CPU
//            clocks per line). The interval across the field reload lasts
//            25 lines (265 lines per field minus 15 intervals of 16).
//   167772   The low byte holds the control bits. Bits 2-5 select a palette
//            register, bit 6 inverts REQA and bit 7 supplies bit 16 on
//            video RAM writes. The high byte reads or writes the selected
//            8-bit palette register. Six bits feed the DACs, two per channel.
//   167774   Bits 8-11 read the mouse (KCGDMouse). Control bit 2 selects
//            the axis.
// Based on MAME (dvk_kcgd.cpp), checked against firmware 181 and the
// replica netlist.
//
// Raster timing follows the netlist and the К556РТ4 PROM dumps in
// docs-external/DVK/KCGD. D33 divides the 30.8 MHz clock for both the CPU
// and the raster. A character cell lasts 16 input clocks or 4 CPU clocks.
// D57/D58 count cells along a line (Q1-Q7). D61 and D62 decode the cell
// number and half-cell (U32) to generate the end-of-line strobe V6, blanking,
// sync, RAS and CPU access windows. V6 clocks the D59/D60 line counter
// (Q8-Q15, reload value 061 octal). D85 supplies Q16 (field) and Q17
// (interlace parity). D63 decodes the line number, Q7 and Q17 to generate
// the field reload V10, field interrupt pulse, vertical blanking and sync.
// D68-D70 latch the PROM outputs on clock edges from D33. At configuration
// time build_scan() simulates this logic in half-cell steps and builds
// a table of events for each field parity.
//
// CPU accesses to video RAM (000000-077777 or 160002 and its aliases)
// wait for D61 bit 3 to open a window at the end of a cell. With the
// supplied PROMs this happens every third cell. RPLY arrives at the end
// of the following cell (D70 latch, D30, D19). The ROM, ВП1-033, ВП1-065
// and address register 160000 reply independently.
class KCGD: public AddressableDevice, public WaitSource
{
public:
    static const unsigned VRAM_WORDS = 65536;
    // Visible lines per field, determined by V7 (D62 and D63)
    static const unsigned LINES = 240;

private:
    Interface i_virq;
    Interface i_vector;
    Interface i_virq_in;
    Interface i_vector_in;
    VirqLine m_irq;
    Interface i_iako;
    Interface i_init;
    // D70 drives the CPU's active-low EVNT input (vector 100). The netlist
    // uses D63 output V9, which stays high in the supplied dump. The ДВК
    // configurations select vertical sync V8 instead (evnt_bit = 2).
    Interface i_evnt;

    std::vector<uint32_t> m_vram;
    KCGDMouse * m_mouse = nullptr;
    unsigned m_ra = 0;              // Video RAM word address (160000)
    unsigned m_control = 0;         // Low byte of 167772
    unsigned m_out = 0;             // Output latch for 167772
    uint8_t m_palette[16] = {};
    unsigned m_csr = 0;             // Writable bits 0, 1, 5 and 6 of 167770
    bool m_reqa = false;            // Bit 16 latched by the last read through 160002
    bool m_line_a = false;          // Interrupt A enabled and REQA asserted
    bool m_line_b = false;          // Interrupt B enabled and REQB asserted
    bool m_reqb = false;
    bool m_pending_a = false;
    bool m_pending_b = false;
    unsigned m_vector_a = 0300;
    unsigned m_vector_b = 0304;

    // Scan tables from build_scan(). All times are in КЦГД CPU clocks.
    struct ScanStep {
        uint32_t t;                 // Clocks since the start of the field
        uint8_t evnt;               // EVNT level from this point on
        uint8_t reqb;               // Q12 level from this point on
    };
    unsigned m_line_clocks = 1;                 // Clocks per line
    std::vector<uint16_t> m_reply;              // Strobe-to-RPLY delay by clock within the line
    std::vector<ScanStep> m_field[2];           // Signal changes for each Q17 value
    std::vector<uint32_t> m_lines[2];           // Start of active video on each line, by Q17
    uint32_t m_field_clocks[2] = {1, 1};
    unsigned m_field_hpos = 0;                  // Clock within the line at field start
    unsigned m_evnt_bit = 1;                    // D63 output bit wired to EVNT
    // Current scan position
    unsigned m_hpos = 0;                        // Clock within the line
    uint32_t m_fpos = 0;                        // Clock within the field
    unsigned m_q17 = 0;                         // Field parity
    unsigned m_step = 0;                        // Next event in m_field[m_q17]
    unsigned m_line = 0;                        // Visible lines started in this field
    unsigned m_fields = 0;                      // Fields completed since power-up

    emulator::Result build_scan(const std::vector<uint8_t> &d61, const std::vector<uint8_t> &d62,
                                const std::vector<uint8_t> &d63);
    void scan_apply(unsigned evnt, unsigned reqb);
    void scan_seek(bool apply);

    void write_vram(unsigned index, unsigned value, unsigned mask);
    bool reqa() const;
    void update_requests();
    void update_irq();
    void reset_registers();

public:
    KCGD(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;
    unsigned int wait_states(unsigned int address, bool write, unsigned int offset) override;
    // Fields completed since power-up
    unsigned fields() const { return m_fields; }
    // Number of visible lines whose active video has started in this field
    // (0..LINES). KCGDDisplay draws up to this count.
    unsigned lines_passed() const { return m_line; }
    // Field parity (Q17). With interlace enabled, field 0 draws even
    // raster lines and field 1 draws odd ones.
    unsigned half_frame() const { return m_q17; }

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    bool debug_writable(unsigned int address) const override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;
    unsigned get_direct(unsigned address) override;

    // The display reads all 17 bits directly from the controller's own RAM.
    // This preserves the pixel format bit and avoids a mapper lookup for each
    // of the 100 words per line. A CPU read through 160002 would latch bit 16
    // for REQA and return only the low 16 bits.
    uint32_t vram(unsigned index) const { return m_vram[index & (VRAM_WORDS - 1)]; }
    // Read the six DAC bits of the eight stored in the two КР1802ИР1 chips
    // without changing the palette index in 167772.
    unsigned palette(unsigned index) const { return m_palette[index & 15] & 077; }
    bool page() const { return (m_csr & 1) != 0; }
    bool interlace() const { return (m_csr & 2) != 0; }

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

// The КЦГД raster is 800 x 480, with 240 visible lines per field. The line
// tables start at byte offsets 015574 (page 0) and 005574 (page 1) in the
// video RAM window. Each table lists the starting word addresses in reverse
// raster order. Each line uses 100 words. Without interlace (firmware 181)
// each pair of raster lines shares the even line's entry, so the surface
// is 800 x 240. A 2-bit pixel of value v selects palette entry 5*v.
// A 4-bit pixel selects entry v.
//
// Each channel uses two bits of the palette register and a resistor DAC.
// According to the replica's designer, U55, U56 and U57 on connector XP4
// carry red, green and blue respectively. The rgb parameter accommodates
// other cable pinouts.
//
// KCGDDisplay follows the KCGD scan counters. As the beam reaches the
// active part of each line (KCGD::lines_passed()), the emulation thread
// draws it using the current line table, video RAM and palette. Mid-field
// palette changes thus produce bands of colour. The render thread calls
// render_all() to fill a surface the beam has yet to draw on. Both paths
// lock the surface. There is no separate video RAM lock.
class KCGDDisplay: public GenericDisplay
{
private:
    KCGD * m_kcgd = nullptr;
    Memory * m_font_rom = nullptr;
    unsigned m_font_offset = 0;
    unsigned m_font_column = 2;           // First glyph pixel within a character cell
    unsigned m_font_map_offset = 0;
    // screen_text() reads the font and code tables from ROM via get_direct()
    // on each request. The machine's ROM selector can change the firmware.
    mutable uint8_t m_font_map[96] = {};          // КОИ-7 Н0 codes 040-0177 to glyph indices
    unsigned m_font_map_h1_offset = 0;
    mutable uint8_t m_font_map_h1[64] = {};       // КОИ-7 Н1 Cyrillic codes 0100-0177
    mutable std::vector<uint8_t> m_font;            // 256 glyphs of 10 bytes each
    void load_font() const;
    uint32_t m_colors[64] = {};             // Renderer colours for all 64 DAC values
    unsigned m_channel[3] = {0, 1, 2};      // Mapping of U55/U56/U57 to R, G, B

    unsigned int m_field = 0;           // KCGD field being drawn
    unsigned int m_half = 0;            // Parity of that field
    unsigned int m_drawn = 0;           // Lines already drawn in that field
    unsigned int m_surface_lines = 0;   // Rows in the renderer's current surface

    void follow_scan();
    void render_line(unsigned v, unsigned half);
    void draw_row(uint32_t * p, unsigned row, const uint32_t * pal) const;
    unsigned line_address(unsigned y) const;
    unsigned pixel(unsigned a, unsigned x) const;
    std::string screen_text() const;

protected:
    void render_all(bool force_render) override;

public:
    KCGDDisplay(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void set_renderer(VideoRenderer &vr) override;
    void get_screen_constraints(unsigned int * sx, unsigned int * sy) override;
    // 240 visible lines per field in either mode
    unsigned int get_scan_lines() override { return 240; }
    // Signal frame completion at the last visible line. See GenericDisplay::own_frames().
    bool own_frames() const override { return true; }
    void clock(unsigned int counter) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void state_restored() override;
};

// The КЦГД mouse connects to XP5. Its count-up and count-down pulses drive a
// 4-bit К555ИЕ7 counter for each axis (D84 for X, D14 for Y). The К555КП14
// multiplexer D15 puts the low three bits of one counter and a button
// bit on AD08-AD11. G1 (control bit 2, the low bit of the palette index)
// selects X and the button on XP5:9 when low, Y and the button on XP5:10
// when high. The КР1801ВП1-033 enables D15 on a read of 167774. This
// follows the replica netlist. MAME uses the low nibble and reverses
// the axis selection described in its own comment.
//
// Firmware versions 181 and 182 and KeyGP leave mouse polling to programs
// the ДВК loads into the КЦГД. Only three counter bits are visible. To
// give the program time to poll before they wrap, the emulator delivers
// at most one step per axis every step_us microseconds. As in MAME,
// moving right or down increments the counter. A pressed button reads
// as 1. Direction and button polarity are unverified on a real mouse.
class KCGDMouse: public ComputerDevice, public HostMouse
{
private:
    unsigned m_x = 0;
    unsigned m_y = 0;
    unsigned m_period = 1;          // Clocks per step
    unsigned m_ticks = 0;
    std::atomic<int> m_dx;
    std::atomic<int> m_dy;
    std::atomic<unsigned> m_buttons;
    // Toolbar switch. When off, the counters hold their values, the buttons
    // are released and the window leaves the pointer free.
    std::atomic<bool> m_on;
    // A click can capture the pointer only after the first read of 167774
    // since reset.
    std::atomic<bool> m_used;
    std::string m_icon;

    static void add_pending(std::atomic<int> &axis, int delta);

public:
    KCGDMouse(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    DeviceOptions get_device_options() override;
    void set_device_option(unsigned option_id, unsigned value_id) override;
    ConfigFields get_config_fields() override { return { mouse_switch_field() }; }

    void move(int dx, int dy, int buttons) override;
    bool mouse_plugged() const override { return m_on; }
    bool mouse_used() const override { return m_used; }

    // Four bits for the selected axis (0 for X and button 1, 1 for Y and button 2)
    unsigned value(unsigned axis) const;
    // A CPU read also marks the mouse as used.
    unsigned read(unsigned axis);

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_kcgd(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_kcgd_mouse(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_kcgd_display(InterfaceManager *im, EmulatorConfigDevice *cd);
