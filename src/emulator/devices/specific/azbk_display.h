// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: AZBK controller of the БК (MAXIOL): the VGA picture, header

#pragma once

#include <cstdint>
#include <vector>

#include "emulator/core.h"

class AZBKVga;

// AZBK VGA display at 1024x768. The azbk-vga raster
// draws each visible line from its registers at line
// start. The frame completes at the end of line 767.
//
// Repeat pixels x1-x8 and lines x1-x4. Base page (4 KiB) and scroll
// buffer row locate 256 words. Start output at the horizontal scroll
// word, low bits first (thread 5556). Palette bases for 1/2/4/8
// bpp are 336 (cells 336-337), 256 + 4p (БК palette p from 177662),
// 320 and 0. With layers use 328 plus the three-plane code at 1
// bpp, palettes 0/1/2 by layer at 2 bpp, 16 * layer at 4 bpp
// and a shared table at 8 bpp. Zero is transparent. Top layer wins.
//
// Draw first into the R5G5B5 frame, then onto the surface.
// Scripts read crc and rgb there and the render thread
// rebuilds the surface without touching AZ RAM. Skip
// lines with unchanged pages, registers and palette.
// Redraw everything every FULL_EVERY frames.
//
// Parameter video names
// the azbk-vga device.
class AZBKDisplay: public GenericDisplay
{
public:
    static const unsigned int WIDTH = 1024;
    static const unsigned int HEIGHT = 768;

private:
    AZBKVga * m_video = nullptr;

    std::vector<uint16_t> m_frame;          // R5G5B5, WIDTH x HEIGHT
    std::vector<uint32_t> m_native;         // R5G5B5 to surface pixel

    // Inputs used to draw the line. Skip redraw if unchanged.
    struct LineKey {
        uint32_t params[16];
        uint32_t pages[6];
        uint32_t gens[6];
        unsigned int count;
        bool valid;
    };
    std::vector<LineKey> m_keys;
    bool m_full_pass = true;
    unsigned int m_since_full = 0;
    uint64_t m_lines_drawn = 0;

    void make_key(unsigned int line, LineKey &key) const;
    void render_line15(unsigned int line, uint16_t * out) const;
    void put_line(unsigned int line);       // copy frame to surface with lock held

protected:
    void render_all(bool force_render) override;

public:
    AZBKDisplay(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void state_restored() override;
    void set_renderer(VideoRenderer &vr) override;
    bool own_frames() const override { return true; }
    bool native_frame_rate(uint64_t &num, uint64_t &den) override;
    void get_screen_constraints(unsigned int * sx, unsigned int * sy) override;

    // From the raster controller
    void draw_line(unsigned int line);
    void frame_done();
    void redraw_all() { m_full_pass = true; }

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_azbk_display(InterfaceManager *im, EmulatorConfigDevice *cd);
