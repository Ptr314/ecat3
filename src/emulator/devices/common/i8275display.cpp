// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Common i8275(КР580ВГ75)-based display controller device

#include <cstring>

#include "i8275display.h"
#include "i8257.h"
#include "emulator/utils.h"

static const uint8_t VG75_8Colors[8][3] = { {  0,   0,   0}, {  0,   0, 255}, {  0, 255,   0}, {  0, 255, 255},
                                            {255,   0,   0}, {255,   0, 255}, {255, 255,   0}, {255, 255, 255}
                                          };

//ZX Spectrum and Арго use RGBI. Blue, red and green have weights 1, 2
//and 4. Attribute bit 6 adds 8 to the palette index. Bit 7 selects flash.
static const uint8_t ZX_16Colors[16][3] = { {  0,   0,   0}, {  0,   0, 192}, {192,   0,   0}, {192,   0, 192},
                                            {  0, 192,   0}, {  0, 192, 192}, {192, 192,   0}, {192, 192, 192},
                                            {  0,   0,   0}, {  0,   0, 255}, {255,   0,   0}, {255,   0, 255},
                                            {  0, 255,   0}, {  0, 255, 255}, {255, 255,   0}, {255, 255, 255}
                                          };

#define CB_BORDER 20

I8275Display::I8275Display(InterfaceManager *im, EmulatorConfigDevice *cd):
      GenericDisplay(im, cd)
    , i_high(this, im, 1, "high", MODE_R)
    , i_palette_page(this, im, 1, "palette_page", MODE_R)
    , i_zx(this, im, 1, "zx", MODE_R)
    , i_border(this, im, 3, "border", MODE_R, CB_BORDER)
    , Palette(nullptr)
    , m_have_frame(false)
    , m_frame_cpl(78)
    , m_frame_lps(30)
    , m_frame_h(10)
    , m_surface_sy(0)
{
    sx = 78*6;
    sy = 30*10;
    memset(&rgba_colors, 0, sizeof(rgba_colors));
    memset(&m_font_code, 0, sizeof(m_font_code));
    memset(&m_font_line, 0, sizeof(m_font_line));
    memset(&m_rows, 0, sizeof(m_rows));
    reset_attr();
}

//Glyph address. The terms occupy disjoint bits,
//so addition simply assembles the address.
unsigned int I8275Display::font_address(unsigned int code, unsigned int line, unsigned int bank) const
{
    if (!m_font_mapped) return m_font_base + bank + code*8 + line;
    return m_font_base + m_font_code[code & 0xFF] + m_font_line[line & 0x0F] + ((bank != 0)? m_font_high : 0);
}

//Palette output bit order varies. On Юниор 1 is red, 2 green
//and 4 blue (checked against COLOR.ATR). The renderer uses
//the reverse order. rgb gives the R, G and B bit positions.
unsigned int I8275Display::map_color(unsigned int v)
{
    if (RGB[0] > 8) return v & 0x07;
    return  ((v >> RGB[2]) & 0x01)
         | (((v >> RGB[1]) & 0x01) << 1)
         | (((v >> RGB[0]) & 0x01) << 2);
}

void I8275Display::set_attr(uint8_t v, unsigned int palette_base)
{
    //With a colour table, attribute bits address the palette.
    //Underline and reverse contribute just like other
    //bits. Юниор uses bit 1 for blink (COLOR.ATR $82,
    //blinking white on black). The palette ignores it,
    //accounting for duplicate entries in half the dump.
    if (Palette != nullptr)
    {
        FAReverse = false;
        FAUnder = false;
        FABlink = (v & 0x02) != 0;
        const unsigned int idx = (v & 0x01) | ((v >> 1) & 0x0E);
        const unsigned int size = Palette->get_size();
        const unsigned int mask = (size > 0)?(size - 1):0;
        FAColor   = map_color(Palette->get_direct(((idx << 1) | palette_base) & mask));
        FAColorBg = map_color(Palette->get_direct(((idx << 1) + 1 + palette_base) & mask));
        return;
    }

    FAReverse = (v & 0x10) != 0;
    FAUnder = (v & 0x20) != 0;
    FABlink = (v & 0x02) != 0;
    FAColorBg = 0;
    if (RGB[0] > 8) {
        FAColor = 7;
    } else {
        FAColor =  ((v >> RGB[2]) & 0x01) +                     //B
                  (((v >> RGB[1]) & 0x01) << 1) +               //G
                  (((v >> RGB[0]) & 0x01) << 2);                //R
        if (RGBInv) FAColor ^= 0x07;
    }
}

void I8275Display::reset_attr()
{
    FAReverse = false;
    FAUnder = false;
    FABlink = false;
    FAColor = 7;
    FAColorBg = 0;
    NextAttr = 0;
}

void I8275Display::clear_rows()
{
    for (unsigned int i = 0; i < I8275D_MAX_ROWS; i++) m_rows[i].len = 0;
    //A stopped display must clear stripes left by the previous frame.
    memset(m_border_line, 0, sizeof(m_border_line));
}

//Follows the geometry of the controller. Returns false while the renderer
//still holds a surface of the previous size - the resize happens on the
//render thread, one frame later
//Report the last complete frame size or false for invalid
//geometry. ZX uses eight pixels per cell instead of six and two
//stream bytes per cell. The 80 positions yield 40 visible cells
//in a 320 by 256 frame containing the 256 by 192 Spectrum screen.
bool I8275Display::frame_size(unsigned int & w, unsigned int & h) const
{
    const unsigned int cpl = m_frame_cpl;
    const unsigned int lps = m_frame_lps;
    if ((cpl < 10) || (lps < 10) || (lps > I8275D_MAX_ROWS)) return false;
    w = m_frame_zx?((cpl/2)*8):(cpl*6);
    h = lps*m_frame_h;
    return true;
}

bool I8275Display::follow_resolution()
{
    unsigned int w, h;
    if (!frame_size(w, h)) return false;

    //Publish dimensions before checking the surface.
    //Emulator::render_screen uses sx/sy to resize it. Otherwise
    //a machine wider than the initial 78 cells (Юниор uses
    //80) could never draw or request a large enough surface.
    //frame_complete() normally publishes the dimensions.
    //Repeat here for a frame restored from a snapshot.
    if ((w != sx) || (h != sy))
    {
        sx = w;
        sy = h;
        screen_valid = false;
        was_updated = true;
        return false;
    }

    //Surface still at the old size. Draw on the next pass.
    if (w > (unsigned int)line_bytes / 4) return false;

    return true;
}

//Blacks the surface out without going through VideoRenderer::fill(). With the
//OpenGL back end that call reaches QImage::fill(), which detaches the
//implicitly shared image the widget is still holding: the renderer would carry
//on with a fresh buffer while render_pixels, taken once in set_renderer(), kept
//pointing at the copy the widget frees underneath us
void I8275Display::clear_surface()
{
    if (render_pixels == nullptr || line_bytes <= 0) return;
    const uint32_t bg = rgba_colors[0];
    const unsigned int words = (unsigned int)line_bytes / 4;
    for (unsigned int y = 0; y < m_surface_sy; y++)
    {
        uint32_t * p = reinterpret_cast<uint32_t *>(
            static_cast<uint8_t *>(render_pixels) + (size_t)y * line_bytes);
        for (unsigned int x = 0; x < words; x++) p[x] = bg;
    }
}

void I8275Display::set_renderer(VideoRenderer &vr)
{
    GenericDisplay::set_renderer(vr);
    vr.FillRGB(VG75_8Colors, rgba_colors, 8);
    vr.FillRGB(ZX_16Colors, zx_colors, 16);
    m_surface_sy = sy;
}

emulator::Result I8275Display::load_config(SystemData *sd)
{
    emulator::Result res = GenericDisplay::load_config(sd);
    if (!res) return res;
    Memory = dynamic_cast<RAM*>(im->dm->get_device_by_name(cd->get_parameter("ram").value));
    Font = dynamic_cast<AddressableDevice*>(im->dm->get_device_by_name(cd->get_parameter("font").value));

    m_font_invert = cd->get_parameter("font_invert", false).value != "0";
    m_font_high_wide = read_confg_value(cd, "font_high_wide", false, (unsigned int)0) != 0;
    m_font_base = read_confg_value(cd, "font_base", false, (unsigned int)0);
    m_zx_bitmap = read_confg_value(cd, "zx_bitmap", false, (unsigned int)0);
    m_zx_attr   = read_confg_value(cd, "zx_attr", false, (unsigned int)0);
    m_cursor_left = read_confg_value(cd, "cursor_left", false, (unsigned int)0);

    const std::string font_map = cd->get_parameter("font_address", false).value;
    if (!font_map.empty())
    {
        if (font_map.size() != 11)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{I8275Display|" + std::string(QT_TRANSLATE_NOOP("I8275Display", "font_address must be 11 characters long")) + "} " + font_map);
        for (unsigned int i = 0; i < 11; i++)
        {
            const unsigned int bit = 1u << (10 - i);
            const char c = font_map[i];
            if (c >= '0' && c <= '7')
            {
                for (unsigned int v = 0; v < 256; v++)
                    if ((v >> (c - '0')) & 1) m_font_code[v] |= bit;
            } else
            if (c >= 'a' && c <= 'd')
            {
                for (unsigned int v = 0; v < 16; v++)
                    if ((v >> (c - 'a')) & 1) m_font_line[v] |= bit;
            } else
            if (c == 'B')
                m_font_high = bit;
            else
            if (c != '-')
                return emulator::Result::error(emulator::ErrorCode::ConfigError,
                    "{I8275Display|" + std::string(QT_TRANSLATE_NOOP("I8275Display", "Unknown font_address character")) + "} " + font_map);
        }
        m_font_mapped = true;
    }
    const std::string palette_name = cd->get_parameter("palette", false).value;
    if (!palette_name.empty())
        Palette = dynamic_cast<ROM*>(im->dm->get_device_by_name(palette_name));
    VG75 = dynamic_cast<I8275*>(im->dm->get_device_by_name(cd->get_parameter("i8275").value));
    DMA = dynamic_cast<I8257*>(im->dm->get_device_by_name(cd->get_parameter("dma").value));
    Channel = parse_numeric_value(cd->get_parameter("channel").value);
    AttrDelay = cd->get_parameter("attr_delay", false).value == "1";
    std::string s = cd->get_parameter("rgb", false).value;
    if (s.empty())
    {
        memset(&RGB, 0xFF, sizeof(RGB));
    } else {
        RGBInv = s[0] == '^';
        if (RGBInv) s = s.substr(1);

        for (unsigned int i=0; i<3; i++)
            RGB[i] = s[i] - '0';
    }

    //The controller does the fetching from now on, and it is this device that
    //the config names the memory, the DMA and the channel on
    VG75->attach(this, DMA, Channel, Memory);

    return emulator::Result::ok();
}

void I8275Display::save_state(StateWriter &w)
{
    GenericDisplay::save_state(w);
    //A whole frame as the controller delivered it, row by row. It is rebuilt
    //within 20 ms of running, but a screenshot taken right after a restore
    //would otherwise come out blank
    w.b("have_frame", m_have_frame);
    w.n("frame_cpl", m_frame_cpl);
    w.n("frame_lps", m_frame_lps);
    w.n("frame_h", m_frame_h);
    //Save ZX mode with the geometry. Otherwise the first
    //draw before frame_complete() uses text width and resizes
    //the surface twice, defeating the saved geometry.
    w.b("frame_zx", m_frame_zx);
    w.b("attr_delay", AttrDelay);
    w.b("fa_reverse", FAReverse);
    w.b("fa_under", FAUnder);
    w.b("fa_blink", FABlink);
    w.n("fa_color", FAColor);
    w.n("fa_color_bg", FAColorBg);
    w.u("next_attr", NextAttr, 8);
    //Save border colour and change count only. The first scan
    //rebuilds per-line colours. Until then the border is uniform.
    w.n("border", m_border);
    w.n64("border_changes", m_border_changes);

    if (!m_have_frame) return;
    const unsigned int rows = (m_frame_lps < I8275D_MAX_ROWS) ? m_frame_lps : I8275D_MAX_ROWS;
    for (unsigned int i = 0; i < rows; i++)
    {
        const RowSnapshot &s = m_rows[i];
        w.push(("row" + std::to_string(i)).c_str());
        w.n("len", s.len);
        w.n("font_bank", s.font_bank);
        w.n("palette_base", s.palette_base);
        w.n("cursor_col", s.cursor_col);
        w.n("cursor_row", s.cursor_row);
        w.n("cursor_mode", s.cursor_mode);
        w.n("add_mode", s.add_mode);
        w.b("transparent", s.transparent);
        w.b("blink", s.blink);
        w.b("blink_char", s.blink_char);
        if (s.len > 0) w.hex("data", s.data, s.len);
        w.pop();
    }
}

emulator::Result I8275Display::load_state(const StateReader &r)
{
    emulator::Result res = GenericDisplay::load_state(r);
    if (!res) return res;
    r.b("have_frame", m_have_frame);
    r.u("frame_cpl", m_frame_cpl);
    r.u("frame_lps", m_frame_lps);
    r.u("frame_h", m_frame_h);
    r.b("frame_zx", m_frame_zx);
    r.b("attr_delay", AttrDelay);
    r.b("fa_reverse", FAReverse);
    r.b("fa_under", FAUnder);
    r.b("fa_blink", FABlink);
    r.u("fa_color", FAColor);
    r.u("fa_color_bg", FAColorBg);
    r.u("next_attr", NextAttr);
    r.u("border", m_border);
    r.n64("border_changes", m_border_changes);
    memset(m_border_line, (uint8_t)(m_border & 0x07), sizeof(m_border_line));

    if (!m_have_frame) return emulator::Result::ok();
    const unsigned int rows = (m_frame_lps < I8275D_MAX_ROWS) ? m_frame_lps : I8275D_MAX_ROWS;
    for (unsigned int i = 0; i < rows; i++)
    {
        RowSnapshot &s = m_rows[i];
        const StateReader sr = r.sub(("row" + std::to_string(i)).c_str());
        sr.u("len", s.len);
        sr.u("font_bank", s.font_bank);
        sr.u("palette_base", s.palette_base);
        sr.u("cursor_col", s.cursor_col);
        sr.u("cursor_row", s.cursor_row);
        sr.u("cursor_mode", s.cursor_mode);
        sr.u("add_mode", s.add_mode);
        sr.b("transparent", s.transparent);
        sr.b("blink", s.blink);
        sr.b("blink_char", s.blink_char);
        if (s.len > 0 && s.len <= I8275_MAX_ROW) sr.hex("data", s.data, s.len);
    }
    return emulator::Result::ok();
}

void I8275Display::get_screen_constraints(unsigned int * sx, unsigned int * sy)
{
    *sx = this->sx;
    *sy = this->sy;
}

void I8275Display::reset(bool cold)
{
    GenericDisplay::reset(cold);
    m_have_frame = false;
    clear_rows();
    reset_attr();
}

//--------------------- I8275RowSink, on the emulation thread -------------

void I8275Display::row_complete(unsigned int row, const uint8_t * data, unsigned int count)
{
    if (row >= I8275D_MAX_ROWS) return;

    RowSnapshot & r = m_rows[row];
    r.len = (count > I8275_MAX_ROW)?I8275_MAX_ROW:count;
    if (r.len > 0) memcpy(r.data, data, r.len);

    r.font_bank   = (i_high.linked > 0)?((i_high.value & 1) << 10):0;
    //Sample both mode lines on the emulation thread. Palette
    //address bit 7 selects the page and bit 6 the font bank.
    r.palette_base = ((i_high.linked > 0)?((i_high.value & 1) << 6):0)
                   | ((i_palette_page.linked > 0)?((i_palette_page.value & 1) << 7):0);
    r.cursor_col  = VG75->RegCursor[0];
    r.cursor_row  = VG75->RegCursor[1];
    r.cursor_mode = VG75->RegMode[3] & 0x30;
    r.add_mode    = VG75->RegMode[3] >> 7;
    r.transparent = VG75->transparent_attributes();
    r.blink       = VG75->Blinker;
    r.blink_char  = VG75->BlinkerChar;
}

void I8275Display::frame_complete()
{
    //Taken here, not while drawing: from now on the frame is described by these
    //three numbers and the row snapshots, and nothing else. Under the surface
    //lock, since the render thread draws from them
    lock_surface();
    m_frame_cpl = VG75->chars_per_row();
    m_frame_lps = VG75->rows_per_screen();
    m_frame_h   = VG75->char_height();
    m_frame_zx  = (i_zx.linked > 0) && ((i_zx.value & 1) != 0) && (m_zx_bitmap != m_zx_attr);
    m_have_frame = true;
    //The size is declared here too, so that the render thread resizes the
    //surface and draws the frame on one pass. Left to follow_resolution(), the
    //first pass only declared it and the second resized: a SCREEN after a mode
    //change that came on the first pass saved the picture of the old size
    //(work-argo-zx at the maximum speed, 480x250 for 320x256)
    unsigned int w, h;
    if (frame_size(w, h) && ((w != sx) || (h != sy)))
    {
        sx = w;
        sy = h;
    }
    screen_valid = false;       //The render thread draws the frame it has
    was_updated = true;
    unlock_surface();
    //The render thread shows it now (the frame hook of the video recorder is
    //set only for a display with a native rate, which this one is not)
    GenericDisplay::frame_complete();
}

//Record border colour as the beam finishes each line.
//Sampling at the end instead of the start offsets
//the pattern by one scan line and preserves the stripes.
void I8275Display::raster_line(unsigned int row, unsigned int line)
{
    if (row >= I8275D_MAX_ROWS || line >= I8275D_MAX_H) return;
    m_border_line[row*I8275D_MAX_H + line] = (uint8_t)(m_border & 0x07);
}

void I8275Display::display_blanked()
{
    clear_rows();
    m_have_frame = false;
    screen_valid = false;
    was_updated = true;
}

void I8275Display::render_all(bool force_render)
{
    if (screen_valid && !force_render) return;

    screen_valid = true;
    was_updated = true;

    if (!m_have_frame || !follow_resolution() || sy != m_surface_sy)
    {
        clear_surface();
        return;
    }

    reset_attr();
    //A frame starts with no attributes. Use entry zero of the
    //current palette page, which need not be white on black.
    if (Palette != nullptr) set_attr(0x80, m_rows[0].palette_base);
    for (unsigned int row = 0; row < m_frame_lps; row++)
    {
        if (m_frame_zx) draw_row_zx(row); else draw_row(row);
    }
}

// One row in ZX Spectrum mode.
//
// Reconstructed from ZX.COM and checked with a running
// Spectrum ROM. The schematic sheet for this mode is missing.
//
// ZX.COM builds an 82-byte ВГ75 row from eight zeros, a field
// attribute, 32 pairs, another field attribute and eight zeros.
// Transparent attributes take no positions. Pairing the 80
// remaining bytes yields 40 eight-pixel cells, four border cells
// on each side of 32 Spectrum columns (256 pixels within 320).
// Of 16 rows of 16 scan lines, 12 carry the 192 Spectrum lines.
//
// Each pair gives a Spectrum attribute address, low byte first.
// The high byte ($58, $59 or $5A) selects a screen third.
// Normal font address wiring routes low byte mask $60
// to bits 7-6 and $1F to bits 4-0. Scan line counter bit 3
// supplies the free bit 5. Combine the same low byte with
// counter bits 0-2 and the screen third to address bitmap data.
// This accounts for four border cells per side, 32 pairs for 32
// columns and 16 scan lines spanning two Spectrum character rows.
void I8275Display::draw_row_zx(unsigned int Lin)
{
    const RowSnapshot & r = m_rows[Lin];
    const unsigned int CPL = m_frame_cpl;
    const unsigned int H = m_frame_h;
    const unsigned int cells = CPL / 2;

    //Strip field attributes. They take no screen space in transparent mode.
    uint8_t s[I8275_MAX_ROW];
    unsigned int n = 0;
    for (unsigned int p = 0; p < r.len && n < CPL; p++)
    {
        const uint8_t v = r.data[p];
        if ((v & 0x80) != 0 && (v & 0x40) == 0) continue;   //Field attribute
        s[n++] = v;
    }
    while (n < CPL) s[n++] = 0;

    for (unsigned int c = 0; c < cells; c++)
    {
        const unsigned int A = s[c*2];
        const unsigned int B = s[c*2 + 1];
        //A pair outside the attribute range denotes border.
        const bool border = (B < 0x58) || (B > 0x5A);
        const unsigned int T = border?0:(B - 0x58);
        const unsigned int Ofs = c*32;

        for (unsigned int i = 0; i < H; i++)
        {
            const unsigned int low = ((A & 0x60) << 1) | ((i >> 3) << 5) | (A & 0x1F);
            uint8_t V = 0;
            //Sample the border per scan line. The Spectrum
            //tape loader changes it about thirty times
            //per frame. One sample per frame would give
            //a flashing solid fill instead of stripes.
            const unsigned int bi = (Lin < I8275D_MAX_ROWS && i < I8275D_MAX_H)
                                        ?m_border_line[Lin*I8275D_MAX_H + i]:0;
            const uint32_t bc = zx_colors[bi & 0x07];
            uint32_t fg = bc, bg = bc;
            if (!border)
            {
                V = (uint8_t)Font->get_value(m_zx_bitmap + (T << 11) + ((i & 7) << 8) + low);
                const unsigned int att = Font->get_value(m_zx_attr + (T << 8) + low);
                const unsigned int bright = (att & 0x40)?8:0;
                fg = zx_colors[(att & 0x07) | bright];
                bg = zx_colors[((att >> 3) & 0x07) | bright];
                if ((att & 0x80) != 0 && r.blink_char) { const uint32_t t = fg; fg = bg; bg = t; }
            }
            uint8_t * base = static_cast<uint8_t *>(render_pixels) + (Lin*H + i)*line_bytes + Ofs;
            for (unsigned int k = 0; k < 8; k++)
                *(uint32_t*)(base + (7-k)*4) = ((V >> k) & 1)?fg:bg;
        }
    }
}

//Draws one character row from the bytes DMA delivered for it. The special
//codes are read exactly as I8275::dma_tick() counted them, or the row would be
//drawn to a different length than it was fetched
void I8275Display::draw_row(unsigned int Lin)
{
    const RowSnapshot & r = m_rows[Lin];
    const unsigned int CPL = m_frame_cpl;
    const unsigned int H = m_frame_h;

    if (r.len == 0)
    {
        //DMA delivered nothing for this row, so there is no video at all - not
        //even the cursor, which the controller draws over the picture rather
        //than instead of it
        const uint32_t bg = rgba_colors[0];
        for (unsigned int i = 0; i < H; i++)
        {
            uint32_t * p = reinterpret_cast<uint32_t *>(
                static_cast<uint8_t *>(render_pixels) + (Lin*H + i)*line_bytes);
            for (unsigned int x = 0; x < CPL*6; x++) p[x] = bg;
        }
        return;
    }

    unsigned int P = 0;
    bool Blk = false;                                       //Blacking symbols after a special code until line end
    uint8_t sign;

    for (unsigned int Col = 0; Col < CPL; Col++)
    {
        //Blank video at opaque field attributes, after
        //special end codes and where DMA supplied no data.
        //Glyph zero is a real letter on Юниор (Cyrillic
        //below $20). Drawing it in blank cells exposed that
        //letter at the start of the МОНИТОР status line.
        bool blanked = false;
        if (Blk || (P >= r.len)) {
            sign = 0x80;
            blanked = true;
        } else {
            sign = r.data[P++];
            if ((sign & 0x80) != 0)
            {
                if (sign == 0xF1)
                {
                    Blk = true;
                    sign = 0x80;
                    blanked = true;
                    P++;
                } else {
                    if ((sign & 0x40) == 0)
                    {
                        //Field Attributes
                        if (!AttrDelay)
                        {
                            set_attr(sign, r.palette_base);
                            NextAttr = 0;
                        } else {
                            NextAttr = sign;
                        }
                        sign = 0x80;
                        blanked = true;
                    }
                    if (r.transparent)
                    {
                        //A transparent attribute leaves its
                        //position for the following character.
                        blanked = (P >= r.len);
                        sign = blanked?0x80:r.data[P++];
                    }
                }
            }
        }
        uint8_t C = sign & 0x7F;
        unsigned int Ofs = Col*24;
        for (unsigned int i = 0; i < H; i++)
        {
            uint8_t V;
            unsigned int Adr = Lin*H + i;
            int ii = (int)i - (int)r.add_mode;
            if (ii < 0) ii += (int)H;
            if ((ii < 8) && !blanked) {
                V = Font->get_value(font_address(C, static_cast<unsigned int>(ii), r.font_bank));
                if (m_font_invert) V = ~V;
            } else {
                V = 0;
            }
            if
            (
                (
                    (Col + m_cursor_left == r.cursor_col) && (Lin == r.cursor_row)
                    &&
                    (
                        ((r.cursor_mode == 0x00) && r.blink) ||             //Blinking block
                        ((r.cursor_mode == 0x10) && (i>7) && r.blink) ||    //Blinking underline
                        (r.cursor_mode == 0x20) ||                          //Non-blinking block
                        ((r.cursor_mode == 0x30) && (i>7))                  //Non-blinking underline
                    )
                )
                || (FAReverse && !blanked)
                || (FABlink && r.blink_char && !blanked)                    //No blink or reverse on blank cells
                || (FAUnder && (i>7))
            ) V = ~V;
            //Index 0 of the palette is black, which is what a zero bit produced
            //before through MapRGB(0,0,0)
            const uint32_t fg = rgba_colors[FAColor];
            const uint32_t bg = rgba_colors[FAColorBg];
            //Graphics bank doubles pixel width. Stretch
            //the low three bits to six pixels per cell.
            const unsigned int wide = (m_font_high_wide && (r.font_bank != 0))?1:0;
            for (unsigned int k = 0; k <6; k++)
            {
                uint8_t c1 = (V >> (k >> wide)) & 1;
                unsigned int p1 = Ofs + (5-k)*4;
                uint8_t * base = static_cast<uint8_t *>(render_pixels) + Adr*line_bytes + p1;
                *(uint32_t*)base = c1 ? fg : bg;
            }
        }
        if (AttrDelay && (NextAttr != 0))
        {
            set_attr(NextAttr, r.palette_base);
            NextAttr = 0;
        }
    }
}

void I8275Display::interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value)
{
    if (callback_id == CB_BORDER)
    {
        const unsigned int v = new_value & 0x07;
        if (v != m_border) { m_border = v; m_border_changes++; }
        return;
    }
    GenericDisplay::interface_callback(callback_id, new_value, old_value);
}

std::vector<DeviceFieldInfo> I8275Display::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = GenericDisplay::get_device_fields();
    r.push_back({"border",         "Border colour on the line, 0-7",      false});
    r.push_back({"border_changes", "Times the border colour has changed", false});
    r.push_back({"border_lines",   "Border colour of each raster line, index = row*16 + line", true});
    r.push_back({"border_seen",    "Bitmask of the border colours present in the frame", false});
    return r;
}

bool I8275Display::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    //The size of the last whole frame, as follow_resolution() will make it:
    //sx/sy follow on the render thread, a wall clock frame later, and a script
    //read them before that whenever the machine ran faster than real time
    if (field == "resolution")
    {
        unsigned int w, h;
        if (m_have_frame && frame_size(w, h))
        {
            out.text = std::to_string(w) + "x" + std::to_string(h);
            return true;
        }
    }
    if (field == "border")         { out.numeric = true; out.width = 8;  out.values.push_back(m_border); return true; }
    if (field == "border_changes") { out.numeric = true; out.width = 32; out.values.push_back((unsigned int)m_border_changes); return true; }
    //Record one bit per border colour seen in the frame.
    //A screenshot depends on the render thread's wall
    //clock and individual stripe positions can drift
    //by fractions of a millisecond with host scheduling.
    //The set of colours is phase independent. Latching once per
    //frame would give only one bit, while per-line sampling
    //shows the colours the program actually displayed.
    if (field == "border_seen")
    {
        out.numeric = true; out.width = 16;
        unsigned int mask = 0;
        const unsigned int rows = (m_frame_lps < I8275D_MAX_ROWS)?m_frame_lps:I8275D_MAX_ROWS;
        for (unsigned int i = 0; i < rows * I8275D_MAX_H; i++)
            mask |= 1u << (m_border_line[i] & 0x07);
        out.values.push_back(mask);
        return true;
    }
    //Individual lines for visual inspection when the colour set differs
    if (field == "border_lines")
    {
        out.numeric = true; out.width = 8;
        const unsigned int last = sizeof(m_border_line) - 1;
        for (unsigned int i = from; i <= to && i <= last; i++)
            out.values.push_back(m_border_line[i]);
        return true;
    }
    return GenericDisplay::get_field(field, from, to, out);
}

ComputerDevice * create_i8275display(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new I8275Display(im, cd);
}
