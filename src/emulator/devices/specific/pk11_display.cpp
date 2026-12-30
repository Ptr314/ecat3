// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Event-driven PK-11/16 display, 08.10.2018 logic, Mdesk #1.

#include "pk11_display.h"
#include "pk11_mmu.h"
#include "emulator/state.h"
#include "emulator/utils.h"
#include "libs/lodepng/lodepng.h"

#include <algorithm>
#include <cstring>

namespace {
unsigned hardware_y(unsigned row)
{
    return row < 12 ? 211 - row : 523 - row;
}

unsigned raster_y(uint64_t t)
{
    return hardware_y((t / 1024) % 312);
}

uint32_t rgba(unsigned h, unsigned l)
{
    const unsigned r = (h & 28) | ((l >> 3) & 3);
    const unsigned g = ((h >> 5) << 3) | (l >> 5);
    const unsigned b = ((h & 3) << 3) | (l & 7);
    return 0xff000000u | (r << 3) | (r >> 2) |
           (((g << 2) | (g >> 4)) << 8) | (((b << 3) | (b >> 2)) << 16);
}

// D21 -> D34. X4/X5 run across joins. The byte select leads the
// nominal pixel position by 2T. A hold can be copied in one run, but
// never across a VRF write, D15 transfer or D68 transition.
enum Action { Hold, LoadLow, LoadHigh, Shift };
struct Step {
    uint8_t byte_shift, action, run;
    uint8_t source, pair;
    static const unsigned Incoming = 32; // D34 above the four VRF bytes
};
struct Shifter {
    Step steps[32][64];  // VD, VN, PB (PN only affects the palette)
    uint8_t nibble[2][256];
    uint8_t pairs[9][16];
    Shifter() {
        for (unsigned i = 0; i < 256; ++i) {
            nibble[0][i] = i & 15;
            nibble[1][i] = i >> 4;
        }
        // Pack two successive D34 states, earlier sample in the low
        // nibble. Each T shifts by 0, 1 or 2 bits, filling with ones.
        for (unsigned a = 0; a < 3; ++a) {
            for (unsigned b = 0; b < 3; ++b) {
                for (unsigned v = 0; v < 16; ++v) {
                    const unsigned first = (v | 0xf0) >> a;
                    pairs[3 * a + b][v] = uint8_t((first & 15) | ((first >> b) << 4));
                }
            }
        }
        for (unsigned m = 0; m < 32; ++m) {
            const unsigned vd = (m >> 2) & 3, vn = m & 3;
            const bool pb = (m & 16) != 0;
            const unsigned period = vd == 3 ? 4 : vd == 2 ? 8 : 16;
            const unsigned bits = vn == 0 ? 1 : vn == 1 ? 2 : vn == 3 && pb ? 8 : 4;
            const unsigned repeat = std::max(1u, period * bits / 8);
            for (int x = 63; x >= 0; --x) {
                Step &s = steps[m][x];
                const unsigned u = x + 2, pos = u % period;
                s.byte_shift = 8 * ((u / period + (vd == 0 ? 2 : 0)) & 3);
                s.action = Hold;
                if (pos == 0) s.action = LoadLow;
                else if (vn == 2 && pb && vd < 2) {
                    // The first two D21.15 terms do not test VD1.
                    if ((vd == 0 && pos % 8 == 4) || (vd == 1 && pos % 4 == 2))
                        s.action = LoadHigh;
                } else if (bits < 8 && pos == period / 2) s.action = LoadHigh;
                else if (pos % repeat == 0) s.action = Shift;
                s.source = s.action == LoadLow ? s.byte_shift :
                           s.action == LoadHigh ? s.byte_shift + 4 : Step::Incoming;
                s.run = 1;
                if (x != 63 && steps[m][x+1].action == Hold &&
                    steps[m][x+1].byte_shift == s.byte_shift)
                    s.run += steps[m][x+1].run;
            }
            const unsigned amount = 1 + (vn & 1);
            for (unsigned x = 0; x < 64; ++x) {
                Step &s = steps[m][x];
                const Step &next = steps[m][(x + 1) & 63];
                const unsigned a = s.action == Shift ? amount : 0;
                const unsigned b = next.action == Shift ? amount : 0;
                s.pair = uint8_t(3 * a + b);
            }
        }
    }
};
const Shifter shifter;

bool refresh(unsigned x, unsigned y)
{
    return y > 210 && x >= 848 && x < 928;
}
}

PK11Display::PK11Display(InterfaceManager *im, EmulatorConfigDevice *cd)
    : RasterDisplay(im, cd)
{
    m_standart = "pk11";
    m_precise_available = true;
    sx = Width;
    sy = Height;
    m_clocked = true;
}

emulator::Result PK11Display::load_config(SystemData *sd)
{
    emulator::Result result = RasterDisplay::load_config(sd);
    if (!result) return result;
    mmu = dynamic_cast<PK11MMU*>(im->dm->get_device_by_name(cd->get_parameter("mmu", false).value, false));
    if (!mmu || m_system_clock != 8000000 || clock_miltiplier != 1 || clock_divider != 1)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "pk11-display: pk11-mmu and 8 MHz domain (1:1) required");
    // Only a new machine starts at T=0. D55 keeps counting across resets
    // on the VM2 bus time axis, including a page already sampled at p11.
    image.assign(Width * Height, rgba(0, 0));
    displayed = image;
    staging.resize(image.size());
    std::fill_n(line, Width, rgba(0, 0));
    std::fill_n(colors, 1024, rgba(0, 0));
    // T=0 starts at Y=211, the last active row of an incomplete field.
    std::copy_n(colors, 1024, frame->palette);
    begin_line(LastY, 0);
    return emulator::Result::ok();
}

void PK11Display::reset(bool cold)
{
    if (!cold) return; // INIT does not restart D55
    compat_lock_guard guard(m_surface_mutex);
    GenericDisplay::reset(true);
    trace.clear();
    trace_left = 0;
}

// D46 at the first CAS rise (p7). Combine the five VU1 sections into
// a single 20-bit adder. A push can commit to the new top immediately:
// there is no intervening stack read before the next falling edge.
template<bool active>
void PK11Display::address(unsigned x, unsigned y)
{
    unsigned next = 0; // unused direct input during blank, as on the S09 stand
    const unsigned k = x & 255;
    if (active) {
        if (!b.count || !b.gate) {
            next = (x & 16) ? b.r : b.stack[b.sp] + 1;
        } else {
            const unsigned vd = (b.mode >> 4) & 3;
            // V7.12: 0100, 0001, 0101, 1111 in time order
            static const unsigned carry[] = {2, 8, 10, 15};
            next = b.mpc + ((carry[vd] >> ((x >> 4) & 3)) & 1);
        }
    } else if (y > 210) {
        // D46 sees neither X8 nor X9 during horizontal blanking.
        switch (k) {
        case 64: b.sp = (b.sp + 3) & 3; break;
        case 80: case 208: next = b.stack[b.sp] + 1; break;
        case 96: case 112: case 128: case 144: next = b.mpc + 1; break;
        case 160:
            b.sp = (b.sp + 1) & 3;
            b.stack[b.sp] = b.mpc;
            next = 1;
            break;
        case 224: case 240: next = b.r; break;
        }
    } else if (y == 210) {
        if (k == 224) next = 1;
        if (k == 240) next = b.r;
    } else if (y >= 202) {
        next = b.mpc + 1;
    } else if (y == 200) {
        if (k == 192) next = b.mpc + 1;
        if (k >= 208) next = b.r;
    }
    b.mpc = next & Mask;
}

// Both page-mode words are fixed by p11. The second CAS is at p14.5.
// The CPU half of this slot has already finished, including a possible WE.
void PK11Display::fetch(uint64_t time)
{
    const unsigned pa = b.mpc << 2;
    b.pair = mmu->physical_pair(pa);
    b.last = time;
    ++b.dma;
    ++b.cas;
    if (trace_left && pa >= trace_lo && pa <= trace_hi) {
        trace.insert(trace.end(), {unsigned(time), unsigned(time >> 32), pa, b.pair, b.mode, b.count});
        --trace_left;
    }
}

template<bool active>
void PK11Display::latch(unsigned x, unsigned y, bool low, bool high)
{
    // The span contains p13, p15 or both. Only the final VRF is
    // observable here. CapturedLine replays the two loads for pixels.
    const unsigned k = x & 240;
    b.vrf = high ? b.pair : (b.vrf & 0xffff0000u) | (b.pair & 65535);
    // Only the first half of a stripe with an expired count can be a
    // descriptor. The second half advances the counter on p15 only.
    if (active && ((x & 16) || b.count)) {
        if (high && (x & 16)) count_stripe();
        return;
    }
    const bool blank = !active && y > 210;
    const bool root = (y == 210 && k == 224) || (y == 200 && k == 192);
    const bool row = (blank || y == 200) && k == 208;
    const bool segment = active || ((blank || y == 200) && k == 224);
    const bool pointer = root || row || segment;
    if (low) {
        if (pointer || (blank && k == 240))
            b.r = (b.r & 0xf0000) | (b.pair & 65535);
        if (active || (blank && (k == 64 || k == 160 || k == 208)))
            b.sp = (b.sp + 3) & 3;
    }
    if (!high) return;

    if (blank && (k == 64 || k == 160)) b.sp = (b.sp + 3) & 3;
    if (y == 200 && k == 176) b.mpc = 1;
    if (pointer) {
        b.r = (b.r & 65535) | ((b.pair >> 16 & 15) << 16);
        if (root) {
            if (y == 210) b.tap = b.r << 2;
            else b.tas = b.r << 2;
        } else {
            if (row) b.tao = b.r << 2;
            else {
                b.descriptor = b.pair;
                if ((active || ((y > LastY || y == 200) && x >= 991)) &&
                    (b.pair & 0x03c00000) == 0x03000000)
                    note_unsupported("VM1/VD3");
            }
            b.sp = (b.sp + 1) & 3;
            b.stack[b.sp] = b.mpc;
            b.mpc = (b.mpc + 1) & Mask;
        }
        b.d14 = ((b.pair >> 20) & 63) | ((b.pair >> 25) & 64);
        b.gate = b.count != 0;
        b.count = (b.pair >> 26) & 31;
    } else if ((blank || y == 200) && k == 240) count_stripe();
}

void PK11Display::count_stripe()
{
    // Isolated LL: load only R.low, and count a stripe, even at x=1023.
    b.r = (b.r & 0xf0000) | (b.pair >> 16);
    b.count = (b.count + 1) & 31;
    b.gate = 1;
}

// D48/D49. Logical index = CA xor 30f. Odd Y writes both planes,
// the following even Y overwrites L only. The first pass is L of bank 3.
void PK11Display::palette(unsigned x, unsigned y, unsigned end)
{
    if (y > 210 || y < 202) return;
    for (unsigned i = x + ((1 - x) & 3); i < end; i += 4) {
        const unsigned n = (((209u-y) >> 1) & 3) * 256 + i / 4;
        const uint8_t data = uint8_t(b.vrf >> ((i & 12) * 2));
        if (y & 1) b.high[n] = data;
        b.low[n] = data;
        colors[n] = rgba(b.high[n], data);
    }
}

void PK11Display::PixelDecoder::decode(unsigned x, unsigned y, unsigned end, unsigned mode,
                                       unsigned vrf, bool gate, const uint32_t (&colors)[1024],
                                       uint32_t (&line)[Width])
{
    const bool visible = y >= LastY && x < Width;
    const bool output = visible || y == 200 || y > LastY;
    // Every mode reloads D34 at x=1022. Earlier blank samples cannot
    // survive that load. Use the incoming line's video selector for its
    // first two samples, also on leaving VSYNC. The palette selector at
    // x=1022 would still see the high byte of the segment descriptor.
    if (!visible) {
        if (end <= 1022) return;
        x = std::max(x, 1022u);
    }
    const unsigned vn = (mode >> 2) & 3;
    const bool wide = (mode & 76) == 76;
    const unsigned bank = wide ? 512 + 256 * (mode & 1) : 4 * (mode & 64);
    const unsigned base = bank + (wide ? 0 : (mode & 15) * 16);
    const unsigned mask = vn == 0 ? 14 : vn == 1 ? 12 : 0;
    const Step *steps = shifter.steps[mode >> 2];
    // CapturedLine splits the span at every change of mode, VRF or gate.
    // Leave the clipped right edge and the carry at 1022 to the scalar path.
    if (visible) {
        const unsigned limit = std::min(end, unsigned(Width - 2));
        while (x + 2 <= limit) {
            const Step &s = steps[x & 63];
            const Step &next = steps[(x + 1) & 63];
            const uint64_t input = (uint64_t(shift) << 32) | vrf;
            unsigned packed = shifter.pairs[s.pair][(input >> s.source) & 15];
            // A load on the second T replaces the upper nibble only.
            if (next.source != Step::Incoming)
                packed = (packed & 15) | (((vrf >> next.source) & 15) << 4);
            for (unsigned i = 0; i < 2; ++i) {
                shift = (packed >> (4 * i)) & 15;
                if (wide)
                    index = bank | ((vrf >> steps[(x + i) & 63].byte_shift) & 240) | shift;
                else
                    index = base | mask | shift;
                line[x + i + 2] = colors[index];
            }
            // Apply both border samples after data. The last pending
            // data sample survives if the next span opens the gate.
            if (!gate) {
                for (unsigned i = 0; i < 2; ++i) {
                    index = ((x + i) & 30) == 24 ? bank : base;
                    line[x + i + 1] = colors[index];
                }
            }
            x += 2;
        }
    }
    while (x < end) {
        const Step &s = steps[x & 63];
        const unsigned data = (vrf >> (y > 200 && y <= 210 ? 24 : s.byte_shift)) & 255;
        if (s.action == Shift)
            shift = (vn & 1) ? 12 | (shift >> 2) : 8 | (shift >> 1);
        else if (s.action != Hold)
            shift = shifter.nibble[s.action - LoadLow][data];
        unsigned n = std::min(unsigned(s.run), end - x);
        // D34 loads at b-2, D68 opens at b-1. Align both to the same
        // stripe boundary b at the output. The two leading samples come
        // from the previous line, before /DAC_EN. Never wrap the trailing
        // prefetch into the visible line.
        const unsigned dst = (x + 2) & 1023;
        if (wide)
            index = bank | (data & 240) | shift;
        else
            index = base | mask | shift;
        if (output && dst < Width)
            std::fill_n(line + dst, std::min(n, Width - dst), colors[index]);
        if (!gate) {
            // NET00109 suppresses D39, not the bank bits from D38.
            // The border overrides the pending data one T later. Its
            // last sample must leave the first pixel of the new stripe.
            const bool middle = visible && (x & 30) == 24;
            if (middle) n = std::min(n, 26 - (x & 31));
            index = middle ? bank : base;
            if (visible && x + 1 < Width)
                std::fill_n(line + x + 1, std::min(n, Width - x - 1), colors[index]);
        }
        x += n;
    }
}

// CLUT writes finish before the first visible line. After a restore the
// saved line already contains the prefix, including any pending border.
void PK11Display::begin_line(unsigned y, unsigned x)
{
    CapturedLine &row = frame->rows[511 - y];
    decoded = x;
    row.from = x;
    row.leading[0] = line[0];
    row.leading[1] = line[1];
    row.pixels = b.pixels;
    row.vrf = b.vrf;
    row.mode = b.mode;
    row.gate = b.gate;
}

void PK11Display::CapturedLine::store(unsigned slot, const Beam &beam)
{
    pairs[slot] = beam.pair;
    control[slot] = uint8_t(beam.mode | (beam.gate << 7));
}

PK11Display::PixelDecoder PK11Display::CapturedLine::decode(
    unsigned y, unsigned end, const uint32_t (&palette)[1024], uint32_t (&line)[Width]) const
{
    PixelDecoder out = pixels;
    unsigned data = vrf, select = mode;
    bool open = gate;
    line[0] = leading[0];
    line[1] = leading[1];
    for (unsigned x = from; x < end; ) {
        const unsigned slot = x >> 4, p = x & 15;
        if (p == 8) select = control[slot] & 127;
        if (p == 13) data = (data & 0xffff0000u) | (pairs[slot] & 65535);
        if (p == 15) {
            data = pairs[slot];
            open = (control[slot] & 128) != 0;
        }
        // The p11 fetch alone changes no pixel input.
        const unsigned stop = p < 8 ? 8 : p < 13 ? 13 : p < 15 ? 15 : 16;
        const unsigned next = std::min(end, x + stop - p);
        out.decode(x, y, next, select, data, open, palette, line);
        x = next;
    }
    return out;
}

// Observations can fall before the last slot is sealed at p15.
// Only transitions strictly before the next T are consumed.
void PK11Display::sync_pixels()
{
    const unsigned x = b.time & 1023, y = raster_y(b.time);
    if (tail) {
        // D34 is reloaded at 1022. Keep only the leading samples already
        // generated in blanking. The rest is the preceding sealed row.
        const uint32_t carry[] = {line[0], line[1]};
        PixelDecoder end = tail->rows[tail_row].decode(511 - tail_row, Width, tail->palette, line);
        std::copy_n(carry, leading_count, line);
        if (tail_pixels) b.pixels = end;
        tail = nullptr;
    }
    if (y < LastY || x == decoded || x >= Width) return;
    CapturedLine &row = frame->rows[511 - y];
    if (x & 15) row.store(x >> 4, b);
    b.pixels = row.decode(y, x, frame->palette, line);
    decoded = x;
}

void PK11Display::set_precise(bool on)
{
    GenericDisplay::set_precise(on);
    // Apply the ini or a command on a stopped machine before its first
    // step, even when resuming a snapshot partway through a field.
    if (!started) im->dm->request_clock_precision(m_precise, true);
}

void PK11Display::clock(unsigned counter)
{
    started = true;
    // HSYNC(2) finishes every crossed line. Always consume the remainder,
    // even before the first HSYNC. Preserve a half CLC from a saved beam.
    const unsigned half = b.time & 1;
    RasterDisplay::clock(counter);
    if (!beam_active() || half) draw_until(current_row(), 2 * line_clock() + half);
}

void PK11Display::HSYNC(unsigned row, unsigned event)
{
    if (event == 2) BEAM(row, line_length());
}

void PK11Display::BEAM(unsigned row, unsigned clocks)
{
    draw_until(row, 2 * clocks);
}

// Consume only edges in [p, q) of one 16T slot. The endpoint can
// come from a bus prefix or from a whole CPU step in either region.
template<bool active>
void PK11Display::advance_slot(unsigned x, unsigned y, unsigned p, unsigned q)
{
    const unsigned slot = x - p;
    if (p <= 7 && q > 7) address<active>(slot, y);
    if (p <= 8 && q > 8) b.mode = b.d14;
    if (q <= 11) return;
    if (!active && refresh(slot, y)) {
        // The first refresh still pops the stack at p11.
        if (slot == 848 && p <= 11) b.sp = (b.sp + 3) & 3;
        return;
    }
    if (p <= 11) fetch(b.time + (11 - p));
    if (p <= 14 && q > 14) ++b.cas; // independent of either VRF load
    if (q == 16 || (p <= 13 && q > 13))
        latch<active>(slot + 15, y, p <= 13, q == 16);
}

void PK11Display::draw_until(unsigned row, unsigned end)
{
    // b.time is the next unconsumed T. Only the raster sets the endpoint.
    const unsigned y = hardware_y(row);
    unsigned x = b.time & 1023;
    while (x < end) {
        const unsigned p = x & 15, ticks = end - x;
        unsigned n;
        if (y >= LastY && x < Width) {
            n = std::min(ticks, 16 - p);
            advance_slot<true>(x, y, p, p + n);
            if (p + n == 16) frame->rows[511 - y].store(x >> 4, b);
        } else {
            // CLUT sees VRF at p1/5/9/13. The two leading pixels at
            // x=1022/1023 also need separate low and high loads.
            unsigned stop = 16;
            if (y <= 210 || x >= 1008)
                stop = p < 13 ? 13 : p < 15 ? 15 : 16;
            n = std::min(ticks, stop - p);
            advance_slot<false>(x, y, p, p + n);
            if (y <= 210) palette(x, y, x + n);
            if (x + n > 1022) {
                b.pixels.decode(x, y, x + n, b.mode, b.vrf, b.gate, colors, line);
                tail_pixels = false;
                if (y == 200 || y > LastY) leading_count = x + n - 1022;
            }
        }
        b.time += n;
        x += n;
        if (x == Width && y >= LastY) {
            // A partial row restored from a snapshot has no full input
            // record. Seal that single row eagerly, using the saved prefix.
            if (frame->rows[511 - y].from) {
                b.pixels = frame->rows[511 - y].decode(y, Width, frame->palette, line);
                frame->prefix.insert(frame->prefix.end(), line, line + Width);
            } else {
                tail = frame;
                tail_row = 511 - y;
                leading_count = 0;
                tail_pixels = true;
            }
            publish(511 - y);
        }
        if (x == 1024) {
            if (y == 200) {
                {
                    compat_lock_guard guard(exchange);
                    previous = frame;
                    for (Capture &next : captures) {
                        if (&next != previous && &next != reader) {
                            frame = &next;
                            break;
                        }
                    }
                    published = 0;
                }
                frame->prefix.clear();
                std::copy_n(colors, 1024, frame->palette);
                begin_line(511, 0);
            } else if (y > LastY) begin_line(y - 1, 0);
            else if (y == LastY && b.time >= Frame) {
                // Do not present the isolated power-on row as a full frame.
                frame->number = b.time / Frame;
                {
                    compat_lock_guard guard(exchange);
                    latest = frame;
                }
                frame_complete();
                // DMA and the shared PIT clock change lists together.
                im->dm->request_clock_precision(m_precise);
            }
        }
    }
}

void PK11Display::get_screen_constraints(unsigned *width, unsigned *height)
{
    *width = Width;
    *height = Height;
}

bool PK11Display::native_frame_rate(uint64_t &num, uint64_t &den)
{
    return raster_frame_rate(num, den);
}

void PK11Display::set_renderer(VideoRenderer &vr)
{
    GenericDisplay::set_renderer(vr);
    {
        compat_lock_guard guard(exchange);
        ++generation;
        shown = 0;
    }
    native_rgba = vr.MapRGB(1, 2, 3) == 0xff030201u;
    if (!native_rgba) {
        // Qt uses BGRA, SDL can use a third channel order.
        for (unsigned i = 0; i < 256; ++i) {
            red[i] = vr.MapRGB(i, 0, 0);
            green[i] = vr.MapRGB(0, i, 0);
            blue[i] = vr.MapRGB(0, 0, i);
        }
    }
}

void PK11Display::copy_line(unsigned row, const uint32_t *src)
{
    uint8_t *dest = static_cast<uint8_t*>(render_pixels) + row * line_bytes;
    if (native_rgba) std::memcpy(dest, src, Width * 4);
    else for (unsigned x = 0; x < Width; ++x) {
        const uint32_t c = src[x];
        const uint32_t pixel = red[c & 255] | green[(c >> 8) & 255] | blue[(c >> 16) & 255];
        std::memcpy(dest + x * 4, &pixel, 4);
    }
}

void PK11Display::publish(unsigned row)
{
    compat_lock_guard guard(exchange);
    published = row + 1;
    dirty[row] = frame->rows[row].from == 0;
    if (!dirty[row]) std::copy_n(line, Width, image.data() + row * Width);
}

bool PK11Display::CapturedLine::matches(const CapturedLine &other) const
{
    return leading[0] == other.leading[0] && leading[1] == other.leading[1] &&
           vrf == other.vrf && mode == other.mode && gate == other.gate &&
           pixels.shift == other.pixels.shift && pixels.index == other.pixels.index &&
           from == other.from &&
           std::memcmp(pairs, other.pairs, sizeof(pairs)) == 0 &&
           std::memcmp(control, other.control, sizeof(control)) == 0;
}

void PK11Display::prepare_present()
{
    uint64_t epoch;
    {
        compat_lock_guard guard(exchange);
        if (!latest || latest->number == shown) return;
        reader = latest;
        epoch = generation;
    }
    const Capture &view = *reader;
    // Restored rows have raw pixels instead of complete input records.
    // Reject the whole field as a key in that case, even on the next pass.
    const bool complete = view.prefix.empty();
    const bool same_palette = complete && cache.valid && cache.generation == epoch &&
        std::memcmp(view.palette, cache.palette, sizeof(view.palette)) == 0;
    std::copy(view.prefix.begin(), view.prefix.end(), staging.begin());
    uint32_t pixels[Width];
    unsigned changed[Height], count = 0;
    for (unsigned i = view.prefix.size() / Width; i < Height; ++i) {
        if (same_palette && view.rows[i].matches(cache.rows[i])) continue;
        cache.ends[i] = view.rows[i].decode(511 - i, Width, view.palette, pixels);
        std::copy_n(pixels, Width, staging.data() + i * Width);
        cache.rows[i] = view.rows[i];
        changed[count++] = i;
    }
    if (complete && !same_palette) std::copy_n(view.palette, 1024, cache.palette);
    cache.generation = epoch;
    cache.valid = complete;

    // Only publication touches the surface. All paths needing both
    // locks take the surface first, including renderer replacement.
    compat_lock_guard surface(m_surface_mutex);
    compat_lock_guard guard(exchange);
    reader = nullptr;
    if (generation != epoch) return;
    shown = view.number;
    // On a partial hit the unchanged rows are already in displayed.
    // Still present the new frame number even if every row matched.
    if (!complete || count == Height) {
        staging.swap(displayed);
    } else {
        for (unsigned j = 0; j < count; ++j) {
            const unsigned offset = changed[j] * Width;
            std::copy_n(staging.data() + offset, Width, displayed.data() + offset);
        }
    }
    screen_valid = false;
    was_updated = true;
}

std::vector<uint8_t> PK11Display::capture_rgba(unsigned *width, unsigned *height)
{
    std::vector<uint8_t> result(Width * Height * 4);
    compat_lock_guard guard(exchange);
    if (image.empty()) return {};
    sync_rows(0, Height);
    std::memcpy(result.data(), image.data(), result.size());
    *width = Width;
    *height = Height;
    return result;
}

// Only sealed rows are read here. The beam can be filling the next row
// while the renderer rebuilds its surface. Never use the live line as scratch.
void PK11Display::sync_rows(unsigned first, unsigned end)
{
    uint32_t pixels[Width];
    for (unsigned i = first; i < end; ++i) {
        if (!dirty[i]) continue;
        const Capture &source = i < published ? *frame : *previous;
        source.rows[i].decode(511 - i, Width, source.palette, pixels);
        std::copy_n(pixels, Width, image.data() + i * Width);
        dirty[i] = false;
    }
}

void PK11Display::read_rows(unsigned first, unsigned end)
{
    // Only the emulation thread can dirty a row. The bytes remain stable
    // after unlocking, even during a concurrent render_all().
    compat_lock_guard guard(exchange);
    sync_rows(first, end);
}

void PK11Display::render_all(bool)
{
    // Called with the surface locked. Never revisit RAM or live CLUT here.
    if (displayed.empty()) return;
    for (unsigned row = 0; row < Height; ++row) copy_line(row, displayed.data() + row * Width);
    screen_valid = true;
    was_updated = true;
}

ComputerDevice *create_pk11_display(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new PK11Display(im, cd);
}

std::vector<DeviceFieldInfo> PK11Display::get_device_fields()
{
    auto fields = GenericDisplay::get_device_fields();
    fields.insert(fields.end(), {
        {"precise_active", "1 when DMA and the shared PIT clock follow VM2 bus cycles", false},
        {"frame", "Completed frames", false}, {"frame_clocks", "CLC per frame", false},
        {"time", "Next raster T, low/high", false}, {"dram_phase", "D55 phase", false},
        {"x", "Raster X", false}, {"y", "Hardware Y", false},
        {"tap", "Palette base PA", false}, {"tas", "Row table base PA", false},
        {"tao", "Segment table base PA", false}, {"lh", "Last segment L, H", false},
        {"mode", "D15 VD, VN, PB, PN", false}, {"length", "D68 remaining stripes", false},
        {"last", "Last DMA T, low/high", false}, {"dma", "Page reads, low/high", false},
        {"cas", "Video CAS strobes, low/high", false},
        {"pipeline", "R, MPC, page, VRF, D14, D15, D68, gate, D34, color index", false},
        {"clut", "Loaded H:L at logical indices", true},
        {"clut_crc", "CRC32 of H and L planes", false},
        {"line_crc", "RGBA CRC32 of published lines", true},
        {"frame_crc", "RGBA CRC32 of published surface", false},
        {"trace", "DMA: T low/high, PA, page, D15, D68", false}
    });
    return fields;
}

bool PK11Display::get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out)
{
    auto &v = out.values;
    if (field == "precise_active") v.push_back(im->dm->precise_clock());
    else if (field == "frame") {
        // The first VSYNC at T=1024 precedes the first complete field.
        v.push_back(b.time < 1024 ? 0 : unsigned((b.time - 1024) / Frame));
    }
    else if (field == "frame_clocks") v.push_back(frame_clocks());
    else if (field == "time" || field == "last" || field == "dma" || field == "cas") {
        const uint64_t value = field == "time" ? b.time : field == "last" ? b.last :
                               field == "dma" ? b.dma : b.cas;
        v = {unsigned(value), unsigned(value >> 32)};
    } else if (field == "dram_phase") v.push_back(b.time & 15);
    else if (field == "x") v.push_back(b.time & 1023);
    else if (field == "y") v.push_back(raster_y(b.time));
    else if (field == "tap") v.push_back(b.tap);
    else if (field == "tas") v.push_back(b.tas);
    else if (field == "tao") v.push_back(b.tao);
    else if (field == "lh") v = {b.descriptor & 65535, b.descriptor >> 16};
    else if (field == "mode") v = {(b.mode >> 4) & 3, (b.mode >> 2) & 3, b.mode >> 6, b.mode & 3};
    else if (field == "length") v.push_back((32 - b.count) & 31);
    else if (field == "pipeline") {
        sync_pixels();
        v = {b.r, b.mpc, b.pair, b.vrf, b.d14, b.mode, b.count, b.gate, b.pixels.shift, b.pixels.index};
    } else if (field == "clut") {
        if (from > to || to >= 1024) return false;
        for (unsigned i = from; i <= to; ++i) v.push_back((b.high[i] << 8) | b.low[i]);
    } else if (field == "clut_crc") v = {lodepng_crc32(b.high, 1024), lodepng_crc32(b.low, 1024)};
    else if (field == "line_crc") {
        if (from > to || to >= Height) return false;
        read_rows(from, to + 1);
        for (unsigned i = from; i <= to; ++i)
            v.push_back(lodepng_crc32(reinterpret_cast<const uint8_t*>(&image[i * Width]), Width * 4));
    } else if (field == "frame_crc") {
        read_rows(0, Height);
        v.push_back(lodepng_crc32(reinterpret_cast<const uint8_t*>(image.data()), image.size() * 4));
    } else if (field == "trace") v = trace;
    else return GenericDisplay::get_field(field, from, to, out);
    out.numeric = true;
    out.width = field == "clut" || field == "lh" ? 16 : 32;
    return true;
}

std::vector<DeviceCommandInfo> PK11Display::get_device_commands()
{
    auto commands = GenericDisplay::get_device_commands();
    commands.push_back({"trace", "n[,lo,hi]", "Record up to n DMA pairs in a physical range"});
    return commands;
}

emulator::Result PK11Display::send_command(const std::string &command, const std::string &parameters)
{
    if (command != "trace") return GenericDisplay::send_command(command, parameters);
    const auto args = split_params(parameters);
    const unsigned n = args.empty() ? 0 : parse_numeric_value(args[0]);
    const unsigned lo = args.size() == 3 ? parse_numeric_value(args[1]) : 0;
    const unsigned hi = args.size() == 3 ? parse_numeric_value(args[2]) : 0x3fffff;
    if (n > Frame / 16 || lo > hi || hi >= 0x400000 || (args.size() > 1 && args.size() != 3))
        return emulator::Result::error(emulator::ErrorCode::BadParameters, "pk11-display: invalid DMA trace bounds");
    trace.clear();
    trace.reserve(n * 6);
    trace_left = n;
    trace_lo = lo;
    trace_hi = hi;
    return emulator::Result::ok();
}

void PK11Display::save_state(StateWriter &w)
{
    sync_pixels();
    read_rows(0, Height);
    // Keep the original snapshot format. state_restored() derives the
    // raster counters from time, the sole saved beam position.
    GenericDisplay::save_state(w);
    w.n64("time", b.time); w.n64("last", b.last);
    w.n64("dma", b.dma); w.n64("cas", b.cas);
    w.n("r", b.r); w.n("mpc", b.mpc); w.n("sp", b.sp); w.array("stack", b.stack, 4);
    w.n("tap", b.tap); w.n("tas", b.tas); w.n("tao", b.tao);
    w.n("descriptor", b.descriptor); w.n("pair", b.pair); w.n("vrf", b.vrf);
    w.n("d14", b.d14); w.n("mode", b.mode); w.n("count", b.count);
    w.n("gate", b.gate); w.n("shift", b.pixels.shift); w.n("index", b.pixels.index);
    w.blob("high", "display/high.bin", b.high, 1024);
    w.blob("low", "display/low.bin", b.low, 1024);
    w.blob("line", "display/line.rgba", reinterpret_cast<const uint8_t*>(line), sizeof(line));
    w.n("image_height", Height);
    w.blob("image", "display/image.rgba", reinterpret_cast<const uint8_t*>(image.data()), image.size() * 4);
}

emulator::Result PK11Display::load_state(const StateReader &r)
{
    emulator::Result result = GenericDisplay::load_state(r);
    if (!result) return result;
    r.n64("time", b.time); r.n64("last", b.last);
    r.n64("dma", b.dma); r.n64("cas", b.cas);
    r.u("r", b.r); r.u("mpc", b.mpc); r.u("sp", b.sp); r.array("stack", b.stack, 4);
    r.u("tap", b.tap); r.u("tas", b.tas); r.u("tao", b.tao);
    r.u("descriptor", b.descriptor); r.u("pair", b.pair); r.u("vrf", b.vrf);
    r.u("d14", b.d14); r.u("mode", b.mode); r.u("count", b.count);
    r.u("gate", b.gate); r.u("shift", b.pixels.shift); r.u("index", b.pixels.index);
    // Earlier snapshots ended at Y=212. Do not reread guest RAM to
    // reconstruct pixels that the old display never captured.
    unsigned height = 300;
    r.u("image_height", height);
    if ((height != 300 && height != Height) ||
        b.sp > 3 || b.mpc > Mask || b.r > Mask || *std::max_element(b.stack, b.stack + 4) > Mask ||
        ((b.tap | b.tas | b.tao) & ~0x3ffffcu) || b.d14 > 127 || b.mode > 127 ||
        b.count > 31 || b.gate > 1 || b.pixels.shift > 15 || b.pixels.index > 1023 || b.last > b.time ||
        !r.blob_into("high", b.high, 1024) || !r.blob_into("low", b.low, 1024) ||
        !r.blob_into("line", reinterpret_cast<uint8_t*>(line), sizeof(line)) ||
        !r.blob_into("image", reinterpret_cast<uint8_t*>(image.data()), Width * height * 4))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "pk11-display: invalid beam or surface state");
    if (height < Height) {
        std::fill(image.begin() + Width * height, image.end(), rgba(0, 0));
        if (raster_y(b.time) == LastY) std::fill_n(line, Width, rgba(0, 0));
    }
    return emulator::Result::ok();
}

void PK11Display::state_restored()
{
    compat_lock_guard guard(m_surface_mutex);
    compat_lock_guard lock(exchange);
    ++generation;
    shown = 0;
    latest = nullptr;
    tail = nullptr;
    seek_progressive((b.time / 1024) % 312, (b.time & 1023) / 2);
    displayed = image;
    std::fill_n(dirty, Height, false);
    for (unsigned i = 0; i < 1024; ++i) colors[i] = rgba(b.high[i], b.low[i]);
    const unsigned y = raster_y(b.time), x = b.time & 1023;
    published = y >= LastY ? 511 - y + (x >= Width) : 0;
    frame->prefix.assign(image.begin(), image.begin() + published * Width);
    if (y >= LastY) {
        frame->prefix.reserve((published + (x < Width && x > 0)) * Width);
        std::copy_n(colors, 1024, frame->palette);
        if (x < Width) begin_line(y, x);
    }
    trace_left = 0;
    trace.clear();
    GenericDisplay::state_restored();
    if (m_renderer_valid && render_pixels && line_bytes >= Width * 4) render_all(false);
}
