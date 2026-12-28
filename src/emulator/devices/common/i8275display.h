// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Common i8275(КР580ВГ75)-based display controller device

#pragma once

#include "emulator/core.h"
#include "emulator/devices/common/i8275.h"

class I8257;

//The tallest screen the 8275 can be programmed for is 64 character rows
#define I8275D_MAX_ROWS 64
//ВГ75 cell height occupies four bits and reaches 16 lines.
#define I8275D_MAX_H    16

class I8275Display: public GenericDisplay, public I8275RowSink
{
private:
    //One character row as the controller delivered it. Besides the bytes DMA
    //fetched, it carries everything outside them the row's appearance depends
    //on, sampled at the moment the beam reached the row: the font bank on the
    //~high line (the Apogey drives it from the CPU's INTE output and can change
    //it inside a frame), the cursor and the two blink phases. The pixels are
    //then drawn on the render thread, which is the only thread allowed to touch
    //the surface, and the picture still comes out as it looked row by row
    struct RowSnapshot {
        uint8_t         data[I8275_MAX_ROW];
        unsigned int    len;
        unsigned int    font_bank;
        unsigned int    palette_base;       //Upper palette address bits
        unsigned int    cursor_col;
        unsigned int    cursor_row;
        unsigned int    cursor_mode;        //RegMode[3] & 0x30
        unsigned int    add_mode;           //Font line shift, RegMode[3] >> 7
        bool            transparent;        //Field attributes take no position
        bool            blink;              //Cursor blink phase
        bool            blink_char;         //Character blink phase
    };

    RAM * Memory;
    //The font can live in RAM. Арго maps it into
    //the CPU address space and fills it in software.
    AddressableDevice * Font;
    I8275 * VG75;
    I8257 * DMA;
    unsigned int Channel;
    Interface i_high;             //Font select
    //Attributes alone do not address the palette.
    //On Юниор the font bank (~high) and colour page
    //(~palette_page) drive the high bits, so identical
    //attributes can yield different text and graphics colours.
    Interface i_palette_page;
    //Арго configuration bit 4 selects ZX Spectrum mode.
    //Reconstructed from ZX.COM and the running Spectrum ROM. See
    //draw_row_zx()
    Interface i_zx;
    //Border colour for ZX mode (draw_row_zx()).
    //Scripts can monitor it too. During Spectrum
    //tape loading the ROM produces border
    //stripes, the only visible sign of progress.
    Interface i_border;
    unsigned int m_border = 0;
    uint64_t m_border_changes = 0;
    //Border colour per scan line. The emulation thread
    //writes during scanning and the render thread
    //reads without a lock, as with the row snapshots.
    //A stripe boundary can appear a frame late.
    //
    //Use a fixed stride because different
    //threads compute and consume the index.
    //Their frame geometries can differ.
    uint8_t m_border_line[I8275D_MAX_ROWS * I8275D_MAX_H];
    bool AttrDelay;
    unsigned int RGB[3];
    bool RGBInv;
    //The eight colours in the pixel format of the renderer
    uint32_t rgba_colors[8];
    //Sixteen Spectrum colours in renderer format,
    //three colour bits and intensity as in Арго RGBI
    uint32_t zx_colors[16];
    unsigned int m_zx_bitmap = 0;   //Spectrum bitmap location
    unsigned int m_zx_attr = 0;     //Spectrum attribute location
    bool m_frame_zx = false;        //Captured with frame geometry

    //Palette ROM lookup. Font pixel selects bit 0, attributes
    //occupy the next bits and bank and page the top two.
    //Adjacent entries give foreground and background.
    ROM * Palette;

    //Field attribute state. It carries from row to row down the screen, so it
    //lives here and is reset once per frame rather than once per row
    bool FAReverse, FAUnder, FABlink;
    unsigned int FAColor;
    unsigned int FAColorBg;
    uint8_t NextAttr;

    RowSnapshot m_rows[I8275D_MAX_ROWS];
    bool m_have_frame;

    //The geometry the finished frame was fetched with. The controller runs on
    //the emulation thread and may be reprogrammed at any moment, so the render
    //thread must never read its registers while laying a frame out - it would
    //draw one row with the width of one raster and the height of another
    unsigned int m_frame_cpl;
    unsigned int m_frame_lps;
    unsigned int m_frame_h;

    //Height of the surface set_renderer() was handed. The renderer is resized
    //on the interface thread, and drawing must stop at the buffer it built
    unsigned int m_surface_sy;

    //Default font wiring on Радио-86РК and related machines
    //concatenates bank, character and scan line (bank*1024 +
    //code*8 + line). For other wiring font_address specifies
    //11 positions from most to least significant. Digits 0-7
    //select code bits, a/b/c/d select scan counter bits, B
    //selects the bank (~high) and '-' ties low. The fields
    //are independent, so precompute three terms and add
    //them instead of assembling every bit for every pixel.
    unsigned int m_font_code[256];
    unsigned int m_font_line[16];
    unsigned int m_font_high = 0;
    bool m_font_mapped = false;
    //Радио-86РК and related ROMs store inverted pixels
    //with zero padding for spacing. Арго writes positive
    //pixels into RAM, so an empty byte gives a blank cell.
    bool m_font_invert = true;
    //Base within the font device. Арго uses page 3
    //of the second RAM bank rather than a separate chip.
    unsigned int m_font_base = 0;
    //Double pixel width in the upper font bank selected
    //by ~high. Юниор graphics show three pixels from
    //the low bits in each six-pixel cell, giving 240 pixels
    //across 80 cells. The ROM already doubles vertically.
    //Each four-line cell holds two pairs of identical lines.
    bool m_font_high_wide = false;
    //Shift the cursor left this many cells relative to the
    //load command. This compensates for software adding one
    //to the column without a hardware offset (see Argo.md).
    unsigned int m_cursor_left = 0;

    unsigned int font_address(unsigned int code, unsigned int line, unsigned int bank) const;
    void draw_row_zx(unsigned int Lin);
    unsigned int map_color(unsigned int v);
    void set_attr(uint8_t v, unsigned int palette_base);
    void reset_attr();
    void clear_rows();
    bool follow_resolution();
    bool frame_size(unsigned int & w, unsigned int & h) const;
    void clear_surface();

public:
    I8275Display(InterfaceManager *im, EmulatorConfigDevice *cd);

    void set_renderer(VideoRenderer &vr) override;
    emulator::Result load_config(SystemData *sd) override;
    void get_screen_constraints(unsigned int * sx, unsigned int * sy) override;
    //Reports the end of each frame itself, see GenericDisplay::own_frames()
    bool own_frames() const override { return true; }
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    void reset(bool cold) override;

    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;
    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;

    //--------------------- I8275RowSink, on the emulation thread -------------
    void row_complete(unsigned int row, const uint8_t * data, unsigned int count) override;
    void raster_line(unsigned int row, unsigned int line) override;
    void frame_complete() override;
    void display_blanked() override;

protected:
    void render_all(bool force_render = false) override;
    virtual void draw_row(unsigned int row);
};

ComputerDevice * create_i8275display(InterfaceManager *im, EmulatorConfigDevice *cd);
