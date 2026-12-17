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
unsigned raster_y(uint64_t t)
{
    const unsigned row = (t / 1024) % 312;
    return row < 12 ? 211 - row : 523 - row;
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
struct Step { uint8_t byte_shift, action, run; };
struct Shifter {
    Step steps[32][64];  // VD, VN, PB (PN only affects the palette)
    uint8_t nibble[2][256];
    Shifter() {
        for (unsigned i = 0; i < 256; ++i) {
            nibble[0][i] = i & 15;
            nibble[1][i] = i >> 4;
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
                s.run = 1;
                if (x != 63 && steps[m][x+1].action == Hold &&
                    steps[m][x+1].byte_shift == s.byte_shift)
                    s.run += steps[m][x+1].run;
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
    : GenericDisplay(im, cd)
{
    sx = Width;
    sy = Height;
    m_clocked = true;
}

emulator::Result PK11Display::load_config(SystemData *sd)
{
    emulator::Result result = GenericDisplay::load_config(sd);
    if (!result) return result;
    mmu = dynamic_cast<PK11MMU*>(im->dm->get_device_by_name(cd->get_parameter("mmu", false).value, false));
    if (!mmu || m_system_clock != 8000000 || clock_miltiplier != 1 || clock_divider != 1)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "pk11-display: pk11-mmu and 8 MHz domain (1:1) required");
    // Only a new machine starts at T=0. D55 keeps counting across resets
    // on the VM2 bus time axis, including a page already sampled at p11.
    image.assign(Width * Height, rgba(0, 0));
    std::fill_n(line, Width, rgba(0, 0));
    std::fill_n(colors, 1024, rgba(0, 0));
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
void PK11Display::address(unsigned x, unsigned y)
{
    unsigned next = 0; // unused direct input during blank, as on the S09 stand
    const unsigned k = x & 255;
    if (y >= 212 && x < Width) {
        if (!b.count || !b.gate) {
            next = (x & 16) ? b.r : b.stack[b.sp] + 1;
        } else {
            const unsigned vd = (b.mode >> 4) & 3;
            // V7.12: 0100, 0001, 0101, 1111 in time order
            static const unsigned carry[] = {2, 8, 10, 15};
            next = b.mpc + ((carry[vd] >> ((x >> 4) & 3)) & 1);
        }
    } else if (y > 210) {
        // D46 sees neither X8 nor X9. On Y211 this pattern repeats.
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
void PK11Display::fetch(unsigned x, unsigned y)
{
    if (refresh(x, y)) {
        if (x == 848 + 11) b.sp = (b.sp + 3) & 3;
        return;
    }
    const unsigned pa = b.mpc << 2;
    b.pair = mmu->physical_byte(pa) | (mmu->physical_byte(pa+1) << 8) |
             (mmu->physical_byte(pa+2) << 16) | (mmu->physical_byte(pa+3) << 24);
    b.last = b.time;
    ++b.dma;
    ++b.cas;
    if (trace_left && pa >= trace_lo && pa <= trace_hi) {
        trace.insert(trace.end(), {unsigned(b.time), unsigned(b.time >> 32), pa, b.pair, b.mode, b.count});
        --trace_left;
    }
}

void PK11Display::latch(unsigned x, unsigned y, bool high)
{
    if (refresh(x, y)) return;
    const unsigned k = x & 240;
    const bool active = y >= 212 && x < Width;
    const bool blank = !active && y > 210;
    const bool root = (y == 210 && k == 224) || (y == 200 && k == 192);
    const bool row = (blank || y == 200) && k == 208;
    const bool segment = ((blank || y == 200) && k == 224) ||
                         (active && !(x & 16) && !b.count);
    const bool pointer = root || row || segment;
    if (!high) {
        b.vrf = (b.vrf & 0xffff0000u) | (b.pair & 65535);
        if (pointer || (blank && k == 240))
            b.r = (b.r & 0xf0000) | (b.pair & 65535);
        if ((blank && (k == 64 || k == 160 || k == 208)) || (active && segment))
            b.sp = (b.sp + 3) & 3;
        return;
    }

    b.vrf = b.pair;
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
                if ((y >= 212 || y == 200) && (x >= 991 || active) &&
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
    } else if ((active && (x & 16)) || ((blank || y == 200) && k == 240)) {
        // Isolated LL: load only R.low, and count a stripe, even at x=1023.
        b.r = (b.r & 0xf0000) | (b.pair >> 16);
        b.count = (b.count + 1) & 31;
        b.gate = 1;
    }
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

void PK11Display::shift_pixels(unsigned x, unsigned y, unsigned end)
{
    const bool visible = y >= 212 && x < Width;
    const bool output = visible || y == 200 || y > 212;
    // Every mode reloads D34 at x=1022. Earlier blank samples cannot
    // survive that load. Use the incoming line's video selector for its
    // first two samples, also on leaving VSYNC. The palette selector at
    // x=1022 would still see the high byte of the segment descriptor.
    if (!visible) {
        if (end <= 1022) return;
        x = std::max(x, 1022u);
    }
    const unsigned vn = (b.mode >> 2) & 3;
    const bool wide = (b.mode & 76) == 76;
    const unsigned bank = wide ? 512 + 256 * (b.mode & 1) : 4 * (b.mode & 64);
    const unsigned base = bank + (wide ? 0 : (b.mode & 15) * 16);
    const Step *steps = shifter.steps[b.mode >> 2];
    while (x < end) {
        const Step &s = steps[x & 63];
        const unsigned data = (b.vrf >> (y > 200 && y <= 210 ? 24 : s.byte_shift)) & 255;
        if (s.action == Shift)
            b.shift = (vn & 1) ? 12 | (b.shift >> 2) : 8 | (b.shift >> 1);
        else if (s.action != Hold)
            b.shift = shifter.nibble[s.action - LoadLow][data];
        unsigned n = std::min(unsigned(s.run), end - x);
        // D34 loads at b-2, D68 opens at b-1. Align both to the same
        // stripe boundary b at the output. The two leading samples come
        // from the previous line, before /DAC_EN. Never wrap the trailing
        // prefetch into the visible line.
        const unsigned dst = (x + 2) & 1023;
        if (wide) {
            b.index = bank | (data & 240) | b.shift;
        } else {
            const unsigned code = vn == 0 ? 14 | (b.shift & 1) :
                                  vn == 1 ? 12 | (b.shift & 3) : b.shift;
            b.index = base | code;
        }
        if (output && dst < Width)
            std::fill_n(line + dst, std::min(n, Width - dst), colors[b.index]);
        if (!b.gate) {
            // NET00109 suppresses D39, not the bank bits from D38.
            // The border overrides the pending data one T later. Its
            // last sample must leave the first pixel of the new stripe.
            const bool middle = visible && (x & 30) == 24;
            if (middle) n = std::min(n, 26 - (x & 31));
            b.index = middle ? bank : base;
            if (visible && x + 1 < Width)
                std::fill_n(line + x + 1, std::min(n, Width - x - 1), colors[b.index]);
        }
        x += n;
    }
}

void PK11Display::clock(unsigned counter)
{
    advance(counter * 2);
}

void PK11Display::advance(unsigned ticks)
{
    // time is the next T. Stop also inside a slot: a bus write before
    // p11 must still be visible, one at the next CLC must not be.
    while (ticks) {
        const unsigned x = b.time & 1023, y = raster_y(b.time), p = x & 15;
        const unsigned stop = p < 8 ? 8 : p < 11 ? 11 : p < 13 ? 13 : p < 15 ? 15 : 16;
        const unsigned n = std::min(ticks, stop - p);
        if (p == 8) b.mode = b.d14;
        if (p == 11) fetch(x, y);
        if (p == 13 || p == 15) latch(x, y, p == 15);
        if (y <= 210) palette(x, y, x + n);
        shift_pixels(x, y, x + n);
        if (p + n == 8) address(x & ~15u, y);
        if (p + n == 15 && !refresh(x, y)) ++b.cas;
        b.time += n;
        ticks -= n;
        if (x + n == Width && y >= 212) publish(511 - y);
        if (x + n == 1024 && y == 212) frame_complete();
    }
}

void PK11Display::get_screen_constraints(unsigned *width, unsigned *height)
{
    *width = Width;
    *height = Height;
}

bool PK11Display::native_frame_rate(uint64_t &num, uint64_t &den)
{
    return reduced_rate(16000000, Frame, num, den);
}

void PK11Display::set_renderer(VideoRenderer &vr)
{
    GenericDisplay::set_renderer(vr);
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

void PK11Display::copy_line(unsigned row)
{
    const uint32_t *src = image.data() + row * Width;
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
    compat_lock_guard guard(m_surface_mutex);
    std::copy_n(line, Width, image.data() + row * Width);
    if (!m_renderer_valid || !render_pixels || line_bytes < Width * 4) return;
    if (!screen_valid) render_all(false);
    else copy_line(row);
    if (row + 1 == Height) was_updated = true;
}

void PK11Display::render_all(bool)
{
    // Called with the surface locked. Never revisit RAM or live CLUT here.
    if (image.empty()) return;
    for (unsigned row = 0; row < Height; ++row) copy_line(row);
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
    if (field == "frame") v.push_back(unsigned(b.time / Frame));
    else if (field == "frame_clocks") v.push_back(Frame / 2);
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
    else if (field == "pipeline")
        v = {b.r, b.mpc, b.pair, b.vrf, b.d14, b.mode, b.count, b.gate, b.shift, b.index};
    else if (field == "clut") {
        if (from > to || to >= 1024) return false;
        for (unsigned i = from; i <= to; ++i) v.push_back((b.high[i] << 8) | b.low[i]);
    } else if (field == "clut_crc") v = {lodepng_crc32(b.high, 1024), lodepng_crc32(b.low, 1024)};
    else if (field == "line_crc") {
        if (from > to || to >= Height) return false;
        for (unsigned i = from; i <= to; ++i)
            v.push_back(lodepng_crc32(reinterpret_cast<const uint8_t*>(&image[i * Width]), Width * 4));
    } else if (field == "frame_crc")
        v.push_back(lodepng_crc32(reinterpret_cast<const uint8_t*>(image.data()), image.size() * 4));
    else if (field == "trace") v = trace;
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
    GenericDisplay::save_state(w);
    w.n64("time", b.time); w.n64("last", b.last);
    w.n64("dma", b.dma); w.n64("cas", b.cas);
    w.n("r", b.r); w.n("mpc", b.mpc); w.n("sp", b.sp); w.array("stack", b.stack, 4);
    w.n("tap", b.tap); w.n("tas", b.tas); w.n("tao", b.tao);
    w.n("descriptor", b.descriptor); w.n("pair", b.pair); w.n("vrf", b.vrf);
    w.n("d14", b.d14); w.n("mode", b.mode); w.n("count", b.count);
    w.n("gate", b.gate); w.n("shift", b.shift); w.n("index", b.index);
    w.blob("high", "display/high.bin", b.high, 1024);
    w.blob("low", "display/low.bin", b.low, 1024);
    w.blob("line", "display/line.rgba", reinterpret_cast<const uint8_t*>(line), sizeof(line));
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
    r.u("gate", b.gate); r.u("shift", b.shift); r.u("index", b.index);
    if (b.sp > 3 || b.mpc > Mask || b.r > Mask || *std::max_element(b.stack, b.stack + 4) > Mask ||
        ((b.tap | b.tas | b.tao) & ~0x3ffffcu) || b.d14 > 127 || b.mode > 127 ||
        b.count > 31 || b.gate > 1 || b.shift > 15 || b.index > 1023 || b.last > b.time ||
        !r.blob_into("high", b.high, 1024) || !r.blob_into("low", b.low, 1024) ||
        !r.blob_into("line", reinterpret_cast<uint8_t*>(line), sizeof(line)) ||
        !r.blob_into("image", reinterpret_cast<uint8_t*>(image.data()), image.size() * 4))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "pk11-display: invalid beam or surface state");
    return emulator::Result::ok();
}

void PK11Display::state_restored()
{
    for (unsigned i = 0; i < 1024; ++i) colors[i] = rgba(b.high[i], b.low[i]);
    trace_left = 0;
    trace.clear();
    compat_lock_guard guard(m_surface_mutex);
    GenericDisplay::state_restored();
    if (m_renderer_valid && render_pixels && line_bytes >= Width * 4) render_all(false);
}
