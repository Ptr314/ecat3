// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Электроника МС 0585 НВ1 video controller and НВ2 expansion

#pragma once

#include <vector>

#include "emulator/core.h"

class E85Display;

// Three 32 KiB pages, blue on НВ1 and red and green
// on НВ2. Software draws via a mapped window or vectors
// (ТО3, ТО6). Three ranges expose НВ1 registers
// at slot offsets 000-177, НВ2 identification
// at the expansion slot with base 400 and a routed
// memory window based at its start address.
//
// Self-test ROM (137130-142444) clarifies the manuals. Line A
// (vector 320) signals frame end and B (324) vector ready, reversing
// the manual's assignment. РСИ offsets apply to display, CPU
// and vector accesses alike. Software coordinates stay aligned
// with the screen while memory contents shift. РКС<0> selects
// 625 lines at 50 Hz when set and 525 at 60 Hz when clear. Words
// display low bit first from left to right (ТО3 fig. 2 and Xhomer).
class E85Video: public AddressableDevice
{
public:
    enum { WORDS = 16384, LINE_WORDS = 64, LINES = 256 };

private:
    Interface i_irqa;               // frame end pulse
    Interface i_irqb;               // vector ready level when enabled
    Interface i_init;

    std::vector<uint16_t> m_planes[3];  // 0 blue, 1 green, 2 red

    bool m_expansion = false;

    unsigned int m_csr = 0;
    unsigned int m_rud1 = 0;
    unsigned int m_rud2 = 0;
    unsigned int m_ruc[8] = {};
    unsigned int m_scroll = 0;
    unsigned int m_x = 0;
    unsigned int m_y = 0;
    unsigned int m_pattern = 0;
    unsigned int m_base = 0;        // window address bits 21-15

    unsigned int m_busy = 0;        // clocks until vector ready
    bool m_vblank = false;
    bool m_even = false;

    unsigned int m_frames = 0;
    unsigned int m_vectors = 0;

    MemoryMapper * m_mapper = nullptr;
    E85Display * m_display = nullptr;

    void clear_registers();
    void update_irqb();
    unsigned int plane_enables() const;
    void set_rud(unsigned int &rud, unsigned int value, unsigned int resolution);
    unsigned int memory_index(unsigned int address) const;
    unsigned int read_register(unsigned int offset) const;
    void write_register(unsigned int offset, unsigned int value);
    void run_vector(unsigned int count);
    void bit_vector(unsigned int plane, unsigned int op, unsigned int count);
    void word_vector(unsigned int plane, unsigned int op, unsigned int count);

public:
    E85Video(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int route(unsigned int address, unsigned int mode) override;
    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    // Raster interface
    void attach_display(E85Display * display) { m_display = display; }
    const uint16_t * plane(unsigned int n) const { return m_planes[n].data(); }
    bool expansion() const { return m_expansion; }
    bool pal() const { return (m_csr & 1) != 0; }
    bool interlaced() const { return (m_csr & 2) != 0; }
    bool even() const { return m_even; }
    bool color_map() const { return (m_csr & 02000) != 0; }
    unsigned int scroll() const { return m_scroll; }
    unsigned int rud1() const { return m_rud1; }
    unsigned int rud2() const { return m_rud2; }
    unsigned int ruc(unsigned int index) const { return m_ruc[index]; }
    void frame_end();
    void frame_start();
};

// Draw scan lines on the surface and notify the controller of frame end.
class E85Display: public GenericDisplay
{
private:
    E85Video * m_video = nullptr;

    unsigned int m_pos = 0;         // clocks within line
    unsigned int m_line = 0;
    unsigned int m_line_clocks = 427;

    // Redraw only after writes or mode changes. Index
    // by physical memory row, independent of screen position.
    bool m_dirty[E85Video::LINES];
    bool m_redraw = true;           // redraw next frame in full
    bool m_full_pass = true;        // redrawing entire current frame
    unsigned int m_since_full = 0;

    std::vector<uint32_t> m_rgba;

    unsigned int frame_lines() const;
    unsigned int frame_clocks() const { return frame_lines() * m_line_clocks; }
    void update_timing();
    void line_done();
    void render_line(unsigned int line);
    void render_line_unlocked(unsigned int line);

protected:
    void render_all(bool force_render) override;

public:
    E85Display(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void state_restored() override;
    void set_renderer(VideoRenderer &vr) override;
    void clock(unsigned int counter) override;
    bool own_frames() const override { return true; }
    bool native_frame_rate(uint64_t &num, uint64_t &den) override;
    void get_screen_constraints(unsigned int * sx, unsigned int * sy) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    void line_changed(unsigned int physical_line) { m_dirty[physical_line & (E85Video::LINES - 1)] = true; }
    void all_changed() { m_redraw = true; }
};

ComputerDevice * create_e85_video(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_e85_display(InterfaceManager *im, EmulatorConfigDevice *cd);
