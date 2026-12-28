// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: КСМ (ДВК character display controller) video output

#pragma once

#include "emulator/core.h"

class DVKKGD;

// ДВК character terminal display. The configuration models КСМ as
// a separate КР580ВМ80А computer with its own ROM. Scan its passive
// 16 KiB video RAM (C000-FFFF) directly to avoid per-cell bus dispatch.
//
// The 800 x 275 raster has 25 rows of 11 lines, 10 x 11 cells
// and 7 x 8 glyphs (ksm_03). The top status row holds 80 characters
// at F8B0. Port A of ВВ55 (~line) selects the first of 24 rows
// in a 48-row ring at E030 with 128 bytes per row. The bottom
// three lines of each cell use the blinking cursor plane 8 KiB
// below. Control codes below 040 blink too (MAME dvk_ksm.cpp).
//
// The render thread draws whole frames at 50 Hz of machine time.
//
// An optional КГД (kgd) overlays 400 x 286 graphics with
// doubled pixels. It takes frame and line sync from КСМ
// (schematic ПБА4.135.998, XP2) and restarts video fetch
// at zero on frame sync. КСМ has 28 character rows per
// frame (D16 ROM rows 4-31). Two provide blanking and
// frame sync, then F830 spaces, status and 24 text rows.
// The 26 visible rows span 286 КГД lines. Text therefore
// starts 11 lines down with F830 above the status row.
class KSMDisplay: public GenericDisplay
{
private:
    Interface i_line;

    Memory * m_vram = nullptr;
    Memory * m_font_rom = nullptr;
    DVKKGD * m_kgd = nullptr;
    unsigned int m_text_top = 0;        // first text scan line
    std::vector<uint8_t> m_font;
    uint32_t m_colors[2] = {0, 0};
    uint8_t m_palette[2][3] = {{0, 0, 0}, {0, 255, 0}};

    unsigned int m_frame_ticks = 0;     // clocks per frame
    unsigned int m_ticks = 0;
    unsigned int m_frame = 0;

    void render_row(unsigned top, unsigned offset, bool blink);
    void render_graphics();

protected:
    void render_all(bool force_render) override;

public:
    KSMDisplay(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void set_renderer(VideoRenderer &vr) override;
    void get_screen_constraints(unsigned int * sx, unsigned int * sy) override;
    void clock(unsigned int counter) override;
    //Reports the end of each frame itself, see GenericDisplay::own_frames()
    bool own_frames() const override { return true; }

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_ksm_display(InterfaceManager *im, EmulatorConfigDevice *cd);
