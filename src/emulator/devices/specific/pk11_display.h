// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 physical DMA, video sequencer and raster.

#pragma once

#include "emulator/core.h"

class PK11MMU;

// The shared 16T DRAM slot, not a scan-line interrupt, advances the
// sequencer. Every read uses the physical module wiring, never HR/UR.
class PK11Display : public GenericDisplay
{
    enum { Width = 832, Height = 300, Frame = 312 * 1024, Mask = 0xfffff };
    PK11MMU *mmu = nullptr;
    struct Beam {
        uint64_t time = 0, last = 0, dma = 0, cas = 0;
        unsigned r = 0, mpc = 0, sp = 0, stack[4] = {};
        unsigned tap = 0, tas = 0, tao = 0, descriptor = 0;
        unsigned pair = 0, vrf = 0, d14 = 0, mode = 0;
        unsigned count = 0, gate = 1, shift = 0, index = 0;
        uint8_t high[1024] = {}, low[1024] = {};
    } b;
    uint32_t colors[1024] = {};
    uint32_t line[Width] = {};
    std::vector<uint32_t> image;
    std::vector<unsigned> trace;
    unsigned trace_left = 0, trace_lo = 0, trace_hi = 0;
    uint32_t red[256], green[256], blue[256];
    bool native_rgba = false;

    void address(unsigned x, unsigned y);
    void fetch(unsigned x, unsigned y);
    void latch(unsigned x, unsigned y, bool high);
    void shift_pixels(unsigned x, unsigned y, unsigned end);
    void palette(unsigned x, unsigned y, unsigned end);
    void publish(unsigned row);
    void copy_line(unsigned row);
    void render_all(bool force) override;
public:
    PK11Display(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned counter) override;
    void advance(unsigned ticks);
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
