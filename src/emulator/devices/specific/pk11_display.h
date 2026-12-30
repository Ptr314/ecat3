// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 physical DMA, video sequencer and raster.

#pragma once

#include "emulator/devices/common/raster_display.h"

class PK11MMU;

// The shared 16T DRAM slot, not a scan-line interrupt, advances the
// sequencer. Every read uses the physical module wiring, never HR/UR.
class PK11Display : public RasterDisplay
{
    enum { Width = 832, LastY = 211, Height = 512 - LastY, Frame = 312 * 1024, Mask = 0xfffff };
    PK11MMU *mmu = nullptr;
    bool started = false;
    bool select_instruction_clock() override { return !im->dm->precise_clock(); }

    // D34 and the last CLUT index carry across spans, even with D68 closed.
    struct PixelDecoder {
        unsigned shift = 0, index = 0;

        // [x, end) stays within one line, with stable inputs from the sequencer.
        void decode(unsigned x, unsigned y, unsigned end, unsigned mode, unsigned vrf,
                    bool gate, const uint32_t (&colors)[1024], uint32_t (&line)[Width]);
    };

    struct Beam {
        uint64_t time = 0, last = 0, dma = 0, cas = 0;
        unsigned r = 0, mpc = 0, sp = 0, stack[4] = {};
        unsigned tap = 0, tas = 0, tao = 0, descriptor = 0;
        unsigned pair = 0, vrf = 0, d14 = 0, mode = 0;
        unsigned count = 0, gate = 1;
        PixelDecoder pixels;
        uint8_t high[1024] = {}, low[1024] = {};
    } b;

    // Each visible 16T slot has one p8 mode, one p11 pair and one p15
    // gate. Separate arrays keep the record at five bytes per slot.
    struct CapturedLine {
        uint32_t pairs[Width / 16];
        uint8_t control[Width / 16];
        uint32_t leading[2], vrf;
        PixelDecoder pixels;
        uint16_t from;
        uint8_t mode, gate;

        bool matches(const CapturedLine &other) const;
        void store(unsigned slot, const Beam &beam);
        PixelDecoder decode(unsigned y, unsigned end, const uint32_t (&palette)[1024],
                            uint32_t (&line)[Width]) const;
    };
    struct Capture {
        CapturedLine rows[Height];
        uint32_t palette[1024];
        // Only the first field resumed from a snapshot may need raw rows.
        std::vector<uint32_t> prefix;
        uint64_t number = 0;
    } captures[3];
    Capture *frame = &captures[0], *previous = &captures[1];

    // The producer retains the previous field for exact observations.
    // The video thread can pin either completed field across any number
    // of rotations. The newest completed field replaces any unread one.
    compat_mutex exchange;
    Capture *latest = nullptr, *reader = nullptr;
    uint64_t generation = 0, shown = 0;
    std::vector<uint32_t> staging, displayed;

    // Video thread only. Keys describe displayed, never the producer's
    // previous field (the reader can skip any number of fields).
    struct DisplayCache {
        CapturedLine rows[Height];
        PixelDecoder ends[Height]; // D34 and index stay with the decoded row on a hit.
        uint32_t palette[1024];
        uint64_t generation = 0;
        bool valid = false;
    } cache;
    void prepare_present() override;
    std::vector<uint8_t> capture_rgba(unsigned *width, unsigned *height) override;

    // Under exchange, [0, published) belongs to frame, the rest
    // to previous. A clean image row may also come straight from a snapshot.
    unsigned published = 0;
    bool dirty[Height] = {};
    void sync_rows(unsigned first, unsigned end);
    void read_rows(unsigned first, unsigned end);

    void begin_line(unsigned y, unsigned x);
    void sync_pixels();
    unsigned decoded = 0;
    // line.rgba retains the preceding row beyond the current beam.
    Capture *tail = nullptr;
    unsigned tail_row = 0, leading_count = 0;
    bool tail_pixels = false;

    uint32_t colors[1024] = {};
    uint32_t line[Width] = {};
    std::vector<uint32_t> image;
    std::vector<unsigned> trace;
    unsigned trace_left = 0, trace_lo = 0, trace_hi = 0;
    uint32_t red[256], green[256], blue[256];
    bool native_rgba = false;

    template<bool active> void address(unsigned x, unsigned y);
    void fetch(uint64_t time);
    template<bool active> void latch(unsigned x, unsigned y, bool low, bool high);
    void count_stripe();
    void palette(unsigned x, unsigned y, unsigned end);
    void HSYNC(unsigned row, unsigned event) override;
    void BEAM(unsigned row, unsigned clocks) override;
    template<bool active> void advance_slot(unsigned x, unsigned y, unsigned p, unsigned q);
    void draw_until(unsigned row, unsigned end);
    void publish(unsigned row);
    void copy_line(unsigned row, const uint32_t *src);
    void render_all(bool force) override;
public:
    PK11Display(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned counter) override;
    bool precise_default() const override { return false; }
    void set_precise(bool on) override;
    bool own_frames() const override { return true; }
    bool native_frame_rate(uint64_t &num, uint64_t &den) override;
    void get_screen_constraints(unsigned *width, unsigned *height) override;
    void set_renderer(VideoRenderer &vr) override;
    void state_restored() override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out) override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
};

ComputerDevice *create_pk11_display(InterfaceManager *im, EmulatorConfigDevice *cd);
